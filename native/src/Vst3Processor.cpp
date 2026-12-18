#include "transmission/Vst3Processor.h"

#include "Vst3HostContext.h"
#include "transmission/Vst3MidiEventConversion.h"

#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/common/memorystream.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace transmission {

struct Vst3Processor::Impl {
    VST3::Hosting::Module::Ptr module;
    // Supplies a Linux run loop as well as the host application, so a plugin's
    // message queue and timers run even with no editor open on this instance.
    Vst3HostContext hostContext;
    std::unique_ptr<Steinberg::Vst::PlugProvider> provider;
    Steinberg::IPtr<Steinberg::Vst::IComponent> component;
    Steinberg::FUnknownPtr<Steinberg::Vst::IAudioProcessor> processor;
    Steinberg::IPtr<Steinberg::Vst::IEditController> controller;
    Steinberg::Vst::HostProcessData processData;
    Steinberg::Vst::EventList inputEvents{256};
    Steinberg::Vst::EventList outputEvents{256};
    Steinberg::Vst::ParameterChanges parameterChanges{256};
    Steinberg::Vst::ParameterChanges outputParameterChanges{256};
    Steinberg::Vst::ProcessContext processContext{};
    static constexpr std::size_t midiChannels = 16;
    static constexpr std::size_t midiControllerCount = 130;
    static constexpr Steinberg::int32 maxParameterQueues = 256;
    static constexpr Steinberg::int32 maxPointsPerParameterQueue = 5;
    std::array<std::array<Steinberg::Vst::ParamID, midiControllerCount>,
               midiChannels> midiControllerAssignments{};
    std::array<std::array<bool, midiControllerCount>,
               midiChannels> hasMidiControllerAssignment{};
    std::array<Steinberg::Vst::Event, maxMidiEventsPerBlock>
        outputEventScratch{};
    std::string name;
    std::size_t inputChannels = 0;
    std::size_t outputChannels = 0;
    std::vector<std::pair<Steinberg::int32, Steinberg::int32>> inputLocations;
    std::vector<std::pair<Steinberg::int32, Steinberg::int32>> outputLocations;
    std::size_t frames = 0;
    bool active = false;
    bool processing = false;
    // The state initialize() set before the first activation, until the
    // restoreState() call that follows it.
    ProcessorState stateFromInitialize;
    bool hasStateFromInitialize = false;
    bool hasAudioInput = false;
    bool hasParameterChanges = false;
    static constexpr std::size_t maxPendingParameters = 256;
    // 0 = free, 1 = producer writing, 2 = ready for the audio thread.
    std::array<std::atomic<std::uint8_t>, maxPendingParameters> pendingParameterSlots{};
    std::array<std::atomic<std::uint32_t>, maxPendingParameters> pendingParameterIds{};
    std::array<std::atomic<double>, maxPendingParameters> pendingParameterValues{};
    std::array<std::atomic<std::uint32_t>, maxPendingParameters> pendingParameterOffsets{};

    ~Impl() {
        if (processing && processor) processor->setProcessing(false);
        if (active && component) component->setActive(false);
        processData.unprepare();
        // Release queried interfaces before the provider terminates the plug-in.
        processor = nullptr;
        controller = nullptr;
        component = nullptr;
        // The run loop keeps running while the plug-in terminates: a JUCE
        // plug-in makes the run loop's thread its message thread, and its
        // disconnect and terminate take a MessageManagerLock, which waits for
        // that thread. Stopped first, it never answers and this hangs (seen
        // unloading Valis after an offline render). A plug-in unregisters its
        // handlers as it terminates, and unregistering waits for a callback
        // in flight, so none runs on a handler it has freed.
        provider.reset();
        // Then stop it before the module is unloaded: no callback may run in
        // the plug-in's code once that is gone.
        hostContext.shutdown();
        module.reset();
    }
};

Vst3Processor::Vst3Processor() = default;
Vst3Processor::~Vst3Processor() = default;

// Sets saved component and controller state on an inactive plug-in.
bool Vst3Processor::applyState(Impl& impl, const ProcessorState& state) {
    if (!state.component.empty()) {
        Steinberg::MemoryStream stream(
            const_cast<std::uint8_t*>(state.component.data()),
            static_cast<Steinberg::TSize>(state.component.size()));
        if (impl.component->setState(&stream) != Steinberg::kResultTrue) return false;
        if (impl.controller) {
            stream.seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
            if (impl.controller->setComponentState(&stream) != Steinberg::kResultTrue &&
                !state.controller.empty())
                return false;
        }
    }
    if (impl.controller && !state.controller.empty()) {
        Steinberg::MemoryStream stream(
            const_cast<std::uint8_t*>(state.controller.data()),
            static_cast<Steinberg::TSize>(state.controller.size()));
        if (impl.controller->setState(&stream) != Steinberg::kResultTrue) return false;
    }
    return true;
}

bool Vst3Processor::initialize(const std::string& modulePath, std::size_t channels,
                               std::size_t frames, double sampleRate,
                               std::string& error) {
    return initialize(modulePath, channels, channels, frames, sampleRate, error);
}

bool Vst3Processor::initialize(const std::string& modulePath,
                               std::size_t inputChannels,
                               std::size_t outputChannels,
                               std::size_t frames, double sampleRate,
                               std::string& error,
                               const ProcessorState* initialState) {
    impl_.reset();
    if (modulePath.empty() || outputChannels == 0 || frames == 0 || sampleRate <= 0.0) {
        error = "module path, output channels, frames, and sample rate must be valid";
        return false;
    }

    auto candidate = std::make_unique<Impl>();
    candidate->module = VST3::Hosting::Module::create(modulePath, error);
    if (!candidate->module) return false;

    Steinberg::Vst::PluginContextFactory::instance().setPluginContext(
        &candidate->hostContext);
    // A factory caches its host context, so this has to be set before any
    // instance is created — and a JUCE plug-in reads its Linux run loop from
    // here (setHostContext in juce_audio_plugin_client_VST3.cpp). Without it a
    // plug-in gets no event loop at all: its message queue fills to the
    // framework limit and its timers never fire.
    candidate->module->getFactory().setHostContext(&candidate->hostContext);

    VST3::Hosting::ClassInfo selected;
    bool found = false;
    for (const auto& info : candidate->module->getFactory().classInfos()) {
        if (info.category() == kVstAudioEffectClass) {
            selected = info;
            found = true;
            break;
        }
    }
    if (!found) {
        error = "module has no VST3 audio effect class";
        return false;
    }

    candidate->provider = std::make_unique<Steinberg::Vst::PlugProvider>(
        candidate->module->getFactory(), selected, true);
    if (!candidate->provider->initialize()) {
        error = "failed to initialize VST3 component";
        return false;
    }
    candidate->component = candidate->provider->getComponentPtr();
    candidate->processor = Steinberg::FUnknownPtr<Steinberg::Vst::IAudioProcessor>(
        candidate->component);
    // getController() adds a reference for its caller: adopt it rather than
    // add another, or the controller outlives the plug-in (and a JUCE
    // controller keeps its host run loop registered after the loop stops).
    candidate->controller = Steinberg::owned(candidate->provider->getController());
    if (!candidate->component || !candidate->processor) {
        error = "VST3 component does not expose IAudioProcessor";
        return false;
    }
    if (candidate->controller) {
        Steinberg::FUnknownPtr<Steinberg::Vst::IMidiMapping> midiMapping(
            candidate->controller);
        if (midiMapping) {
            for (Steinberg::int16 channel = 0;
                 channel < static_cast<Steinberg::int16>(
                     Impl::midiChannels); ++channel) {
                for (Steinberg::int16 controller = 0;
                     controller < static_cast<Steinberg::int16>(
                         Impl::midiControllerCount); ++controller) {
                    Steinberg::Vst::ParamID parameterId =
                        Steinberg::Vst::kNoParamId;
                    if (midiMapping->getMidiControllerAssignment(
                            0, channel, controller, parameterId) ==
                        Steinberg::kResultTrue) {
                        candidate->midiControllerAssignments[channel]
                            [controller] = parameterId;
                        candidate->hasMidiControllerAssignment[channel]
                            [controller] = true;
                    }
                }
            }
        }
    }

    const auto inputBusCount = candidate->component->getBusCount(
        Steinberg::Vst::kAudio, Steinberg::Vst::kInput);
    const auto outputBusCount = candidate->component->getBusCount(
        Steinberg::Vst::kAudio, Steinberg::Vst::kOutput);
    if (outputBusCount < 1) {
        error = "VST3 effect has no audio output bus";
        return false;
    }

    Steinberg::Vst::ProcessSetup setup{};
    setup.processMode = Steinberg::Vst::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    setup.maxSamplesPerBlock = static_cast<Steinberg::int32>(frames);
    setup.sampleRate = sampleRate;
    if (candidate->processor->setupProcessing(setup) != Steinberg::kResultOk) {
        error = "VST3 setupProcessing failed";
        return false;
    }
    for (Steinberg::int32 index = 0; index < inputBusCount; ++index) {
        if (candidate->component->activateBus(Steinberg::Vst::kAudio,
                                               Steinberg::Vst::kInput, index, true) != Steinberg::kResultOk) {
            error = "VST3 input bus activation failed";
            return false;
        }
    }
    for (Steinberg::int32 index = 0; index < outputBusCount; ++index) {
        if (candidate->component->activateBus(Steinberg::Vst::kAudio,
                                               Steinberg::Vst::kOutput, index, true) != Steinberg::kResultOk) {
            error = "VST3 output bus activation failed";
            return false;
        }
    }
    if (!candidate->processData.prepare(*candidate->component, 0,
                                        Steinberg::Vst::kSample32)) {
        error = "failed to prepare VST3 process buffers";
        return false;
    }
    candidate->hasAudioInput = inputBusCount > 0 && candidate->processData.numInputs > 0;
    for (Steinberg::int32 bus = 0; bus < candidate->processData.numInputs; ++bus)
        for (Steinberg::int32 channel = 0;
             channel < candidate->processData.inputs[bus].numChannels; ++channel)
            candidate->inputLocations.emplace_back(bus, channel);
    for (Steinberg::int32 bus = 0; bus < candidate->processData.numOutputs; ++bus)
        for (Steinberg::int32 channel = 0;
             channel < candidate->processData.outputs[bus].numChannels; ++channel)
            candidate->outputLocations.emplace_back(bus, channel);
    if (candidate->outputLocations.size() < outputChannels ||
        candidate->inputLocations.size() < inputChannels) {
        error = "VST3 effect does not provide the requested channel count";
        return false;
    }
    candidate->inputLocations.resize(inputChannels);
    candidate->outputLocations.resize(outputChannels);
    if (initialState &&
        (!initialState->component.empty() || !initialState->controller.empty()) &&
        applyState(*candidate, *initialState)) {
        candidate->stateFromInitialize = *initialState;
        candidate->hasStateFromInitialize = true;
    }
    // A plug-in that rejects the state is left to restoreState, which reports it.
    if (candidate->component->setActive(true) != Steinberg::kResultOk) {
        error = "VST3 component activation failed";
        return false;
    }
    candidate->active = true;
    const auto processingResult = candidate->processor->setProcessing(true);
    if (processingResult != Steinberg::kResultOk &&
        processingResult != Steinberg::kNotImplemented &&
        processingResult != Steinberg::kInvalidArgument) {
        error = "VST3 processor activation failed";
        return false;
    }
    candidate->processing = true;
    candidate->name = selected.name();
    candidate->inputChannels = inputChannels;
    candidate->outputChannels = outputChannels;
    candidate->frames = frames;
    candidate->processContext.sampleRate = sampleRate;
    candidate->processContext.state = Steinberg::Vst::ProcessContext::kPlaying |
                                      Steinberg::Vst::ProcessContext::kTempoValid |
                                      Steinberg::Vst::ProcessContext::kProjectTimeMusicValid |
                                      Steinberg::Vst::ProcessContext::kTimeSigValid;
    candidate->processContext.tempo = 120.0;
    candidate->processContext.projectTimeMusic = 0.0;
    candidate->processContext.timeSigNumerator = 4;
    candidate->processContext.timeSigDenominator = 4;
    impl_ = std::move(candidate);
    return true;
}

bool Vst3Processor::ready() const noexcept { return impl_ && impl_->processing; }

bool Vst3Processor::reconfigure(std::size_t frames, std::string& error) {
    if (!ready() || frames == 0) {
        error = "VST3 processor is not initialized or frames is zero";
        return false;
    }
    if (frames == impl_->frames) return true;
    if (impl_->processing)
        impl_->processor->setProcessing(false);
    if (impl_->active)
        impl_->component->setActive(false);
    Steinberg::Vst::ProcessSetup setup{};
    setup.processMode = Steinberg::Vst::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    setup.maxSamplesPerBlock = static_cast<Steinberg::int32>(frames);
    setup.sampleRate = impl_->processContext.sampleRate;
    if (impl_->processor->setupProcessing(setup) != Steinberg::kResultOk) {
        error = "VST3 setupProcessing failed during reconfigure";
        return false;
    }
    if (impl_->component->setActive(true) != Steinberg::kResultOk) {
        error = "VST3 component activation failed during reconfigure";
        return false;
    }
    const auto processingResult = impl_->processor->setProcessing(true);
    if (processingResult != Steinberg::kResultOk &&
        processingResult != Steinberg::kNotImplemented &&
        processingResult != Steinberg::kInvalidArgument) {
        error = "VST3 processor activation failed during reconfigure";
        return false;
    }
    impl_->frames = frames;
    return true;
}

const std::string& Vst3Processor::pluginName() const noexcept {
    static const std::string empty;
    return impl_ ? impl_->name : empty;
}

bool Vst3Processor::setParameter(std::uint32_t parameterId, double normalizedValue,
                                 std::string& error) {
    if (!ready()) {
        error = "VST3 processor is not initialized";
        return false;
    }
    if (normalizedValue < 0.0 || normalizedValue > 1.0) {
        error = "VST3 parameter value must be normalized to [0, 1]";
        return false;
    }
    if (!enqueueParameter(parameterId, normalizedValue, 0)) {
        error = "VST3 parameter queue is full";
        return false;
    }
    return true;
}

bool Vst3Processor::captureState(ProcessorState& state, std::string& error) {
    state = {};
    if (!ready()) {
        error = "VST3 processor is not initialized";
        return false;
    }
    Steinberg::MemoryStream componentStream;
    if (impl_->component->getState(&componentStream) ==
        Steinberg::kResultTrue) {
        const auto size = static_cast<std::size_t>(
            componentStream.getSize());
        const auto* data = reinterpret_cast<const std::uint8_t*>(
            componentStream.getData());
        if (data && size != 0)
            state.component.assign(data, data + size);
    }
    if (impl_->controller) {
        Steinberg::MemoryStream controllerStream;
        if (impl_->controller->getState(&controllerStream) ==
            Steinberg::kResultTrue) {
            const auto size = static_cast<std::size_t>(
                controllerStream.getSize());
            const auto* data = reinterpret_cast<const std::uint8_t*>(
                controllerStream.getData());
            if (data && size != 0)
                state.controller.assign(data, data + size);
        }
    }
    return true;
}

bool Vst3Processor::restoreState(const ProcessorState& state,
                                 std::string& error) {
    if (!ready()) {
        error = "VST3 processor is not initialized";
        return false;
    }
    if (state.component.empty() && state.controller.empty()) return true;
    if (impl_->hasStateFromInitialize) {
        const bool same = state.component == impl_->stateFromInitialize.component &&
                          state.controller == impl_->stateFromInitialize.controller;
        impl_->hasStateFromInitialize = false;
        impl_->stateFromInitialize = {};
        if (same) return true;
    }
    if (impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processing = false;
    }
    if (impl_->active) {
        impl_->component->setActive(false);
        impl_->active = false;
    }
    // Re-activate the plugin in its current (default) state and return false
    // so the caller can decide to continue without the saved state.
    auto reactivateDefault = [this, &error]() -> bool {
        if (impl_->component->setActive(true) != Steinberg::kResultTrue) {
            error += " — component reactivation also failed";
            return false;
        }
        impl_->active = true;
        const auto r = impl_->processor->setProcessing(true);
        if (r != Steinberg::kResultOk && r != Steinberg::kNotImplemented &&
            r != Steinberg::kInvalidArgument) {
            error += " — processor reactivation also failed";
            return false;
        }
        impl_->processing = true;
        return false; // saved state was not applied
    };

    if (!state.component.empty()) {
        Steinberg::MemoryStream stream(
            const_cast<std::uint8_t*>(state.component.data()),
            static_cast<Steinberg::TSize>(state.component.size()));
        if (impl_->component->setState(&stream) !=
            Steinberg::kResultTrue) {
            error = "VST3 component rejected saved state";
            return reactivateDefault();
        }
        if (impl_->controller) {
            stream.seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
            if (impl_->controller->setComponentState(&stream) !=
                    Steinberg::kResultTrue &&
                !state.controller.empty()) {
                error = "VST3 controller rejected component state";
                return reactivateDefault();
            }
        }
    }
    if (impl_->controller && !state.controller.empty()) {
        Steinberg::MemoryStream stream(
            const_cast<std::uint8_t*>(state.controller.data()),
            static_cast<Steinberg::TSize>(state.controller.size()));
        if (impl_->controller->setState(&stream) !=
            Steinberg::kResultTrue) {
            error = "VST3 controller rejected saved state";
            return reactivateDefault();
        }
    }
    if (impl_->component->setActive(true) != Steinberg::kResultTrue) {
        error = "VST3 component activation failed after restoring state";
        return false;
    }
    impl_->active = true;
    const auto processingResult = impl_->processor->setProcessing(true);
    if (processingResult != Steinberg::kResultOk &&
        processingResult != Steinberg::kNotImplemented &&
        processingResult != Steinberg::kInvalidArgument) {
        error = "VST3 processor activation failed after restoring state";
        return false;
    }
    impl_->processing = true;
    return true;
}

bool Vst3Processor::enqueueParameter(std::uint32_t parameterId, double normalizedValue,
                                     std::uint32_t sampleOffset) noexcept {
    if (!ready() || normalizedValue < 0.0 || normalizedValue > 1.0) return false;
    for (std::size_t index = 0; index < Impl::maxPendingParameters; ++index) {
        std::uint8_t available = 0;
        if (impl_->pendingParameterSlots[index].compare_exchange_strong(
                available, 1, std::memory_order_acquire, std::memory_order_relaxed)) {
            impl_->pendingParameterIds[index].store(parameterId, std::memory_order_relaxed);
            impl_->pendingParameterValues[index].store(normalizedValue, std::memory_order_relaxed);
            impl_->pendingParameterOffsets[index].store(sampleOffset, std::memory_order_relaxed);
            impl_->pendingParameterSlots[index].store(2, std::memory_order_release);
            return true;
        }
    }
    return false;
}

void Vst3Processor::applyPendingParameters() noexcept {
    if (!ready()) return;
    impl_->parameterChanges.clearQueue();
    impl_->hasParameterChanges = false;
    Steinberg::int32 queueIndex = 0;
    for (std::size_t index = 0; index < Impl::maxPendingParameters; ++index) {
        std::uint8_t ready = 2;
        if (!impl_->pendingParameterSlots[index].compare_exchange_strong(
                ready, 0, std::memory_order_acquire, std::memory_order_relaxed)) continue;
        auto* queue = impl_->parameterChanges.addParameterData(
            static_cast<Steinberg::Vst::ParamID>(impl_->pendingParameterIds[index].load(std::memory_order_relaxed)),
            queueIndex);
        if (!queue) continue;
        Steinberg::int32 pointIndex = 0;
        // The offset was bounded to the block by the graph at enqueue time,
        // so the point always lands inside the block being built here.
        const auto offset = static_cast<Steinberg::int32>(
            impl_->pendingParameterOffsets[index].load(std::memory_order_relaxed));
        if (queue->addPoint(offset, impl_->pendingParameterValues[index].load(std::memory_order_relaxed), pointIndex) ==
            Steinberg::kResultOk) impl_->hasParameterChanges = true;
    }
}

void Vst3Processor::process(const float* const* inputs, float* const* outputs,
                            std::size_t channels, std::size_t frames) noexcept {
    processWithMidi(inputs, outputs, channels, frames, nullptr, 0);
}

void Vst3Processor::processWithMidi(const float* const* inputs, float* const* outputs,
                                    std::size_t channels, std::size_t frames,
                                    const MidiEvent* events, std::size_t eventCount) noexcept {
    if (!impl_ || channels != impl_->inputChannels ||
        channels != impl_->outputChannels) {
        if (outputs)
            for (std::size_t channel = 0; channel < channels; ++channel)
                if (outputs[channel])
                    std::fill_n(outputs[channel], frames, 0.0F);
        return;
    }
    processWithMidi(inputs, impl_->inputChannels, outputs, impl_->outputChannels,
                    frames, events, eventCount);
}

void Vst3Processor::process(const float* const* inputs, std::size_t inputChannels,
                            float* const* outputs, std::size_t outputChannels,
                            std::size_t frames) noexcept {
    processWithMidi(inputs, inputChannels, outputs, outputChannels, frames, nullptr, 0);
}

void Vst3Processor::processWithMidi(
    const float* const* inputs, std::size_t inputChannels,
    float* const* outputs, std::size_t outputChannels, std::size_t frames,
    const MidiEvent* events, std::size_t eventCount) noexcept {
    if (!ready() || (inputChannels != 0 && !inputs) || !outputs ||
        inputChannels != impl_->inputChannels ||
        outputChannels != impl_->outputChannels || frames != impl_->frames) {
        if (outputs) {
            for (std::size_t channel = 0; channel < outputChannels; ++channel)
                if (outputs[channel]) std::fill(outputs[channel], outputs[channel] + frames, 0.0F);
        }
        return;
    }
    impl_->processData.numSamples = static_cast<Steinberg::int32>(frames);
    impl_->processData.processContext = &impl_->processContext;
    for (std::size_t channel = 0; channel < inputChannels; ++channel) {
        if (!inputs[channel]) return;
        const auto [bus, busChannel] = impl_->inputLocations[channel];
        impl_->processData.setChannelBuffer(
            Steinberg::Vst::kInput, bus, busChannel,
            const_cast<float*>(inputs[channel]));
    }
    for (std::size_t channel = 0; channel < outputChannels; ++channel) {
        if (!outputs[channel]) return;
        const auto [bus, busChannel] = impl_->outputLocations[channel];
        impl_->processData.setChannelBuffer(
            Steinberg::Vst::kOutput, bus, busChannel, outputs[channel]);
    }
    impl_->inputEvents.clear();
    impl_->outputEvents.clear();
    impl_->outputParameterChanges.clearQueue();
    for (std::size_t index = 0; index < eventCount; ++index) {
        const auto& midi = events[index];
        Steinberg::Vst::Event event{};
        if (midiToVst3Event(midi, frames, event)) {
            impl_->inputEvents.addEvent(event);
            continue;
        }
        Vst3MidiControllerChange change;
        if (!midiToVst3ControllerChange(midi, frames, change) ||
            !impl_->hasMidiControllerAssignment[change.channel]
                [change.controllerNumber])
            continue;
        const auto parameterId =
            impl_->midiControllerAssignments[change.channel]
                [change.controllerNumber];
        Steinberg::Vst::IParamValueQueue* queue = nullptr;
        const auto queueCount = impl_->parameterChanges.getParameterCount();
        for (Steinberg::int32 queueIndex = 0;
             queueIndex < queueCount; ++queueIndex) {
            auto* candidate =
                impl_->parameterChanges.getParameterData(queueIndex);
            if (candidate && candidate->getParameterId() == parameterId) {
                queue = candidate;
                break;
            }
        }
        if (!queue && queueCount < Impl::maxParameterQueues) {
            Steinberg::int32 queueIndex = 0;
            queue = impl_->parameterChanges.addParameterData(
                parameterId, queueIndex);
        }
        if (!queue ||
            queue->getPointCount() >=
                Impl::maxPointsPerParameterQueue)
            continue;
        Steinberg::int32 pointIndex = 0;
        if (queue->addPoint(change.sampleOffset,
                            change.normalizedValue, pointIndex) ==
            Steinberg::kResultTrue)
            impl_->hasParameterChanges = true;
    }
    impl_->processData.inputEvents = &impl_->inputEvents;
    impl_->processData.outputEvents = &impl_->outputEvents;
    impl_->processData.inputParameterChanges =
        impl_->hasParameterChanges ? &impl_->parameterChanges : nullptr;
    impl_->processData.outputParameterChanges = &impl_->outputParameterChanges;
    if (impl_->processor->process(impl_->processData) != Steinberg::kResultOk) {
        for (std::size_t channel = 0; channel < outputChannels; ++channel)
            if (outputs[channel]) std::fill(outputs[channel], outputs[channel] + frames, 0.0F);
    }
}

void Vst3Processor::setProcessContext(const AudioProcessContext& context) noexcept {
    if (!impl_) return;
    impl_->processContext.projectTimeMusic = context.projectTimeMusic;
    impl_->processContext.tempo = context.tempo;
    const double beatsPerBar = impl_->processContext.timeSigNumerator > 0
        ? static_cast<double>(impl_->processContext.timeSigNumerator)
        : 4.0;
    const double beatType = impl_->processContext.timeSigDenominator > 0
        ? static_cast<double>(impl_->processContext.timeSigDenominator)
        : 4.0;
    const double barLengthQuarters = beatsPerBar * 4.0 / beatType;
    const double bar = std::floor(context.projectTimeMusic / barLengthQuarters);
    impl_->processContext.barPositionMusic = bar * barLengthQuarters;
    impl_->processContext.state = Steinberg::Vst::ProcessContext::kTempoValid |
                                  Steinberg::Vst::ProcessContext::kProjectTimeMusicValid |
                                  Steinberg::Vst::ProcessContext::kTimeSigValid |
                                  Steinberg::Vst::ProcessContext::kBarPositionValid;
    if (context.playing)
        impl_->processContext.state |= Steinberg::Vst::ProcessContext::kPlaying;
}

std::size_t Vst3Processor::takeOutputMidi(MidiEvent* events,
                                         std::size_t capacity) noexcept {
    if (!impl_ || !events || capacity == 0) return 0;
    const auto available = std::min<std::size_t>(
        static_cast<std::size_t>(std::max<Steinberg::int32>(
            0, impl_->outputEvents.getEventCount())),
        impl_->outputEventScratch.size());
    std::size_t copied = 0;
    for (std::size_t index = 0; index < available; ++index) {
        Steinberg::Vst::Event event{};
        if (impl_->outputEvents.getEvent(static_cast<Steinberg::int32>(index), event) !=
            Steinberg::kResultOk) continue;
        impl_->outputEventScratch[copied++] = event;
    }
    return convertVst3OutputEvents(
        impl_->outputEventScratch.data(), copied, events, capacity);
}

} // namespace transmission
