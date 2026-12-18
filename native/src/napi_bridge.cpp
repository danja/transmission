#include "transmission/AudioClipProcessor.h"
#include "transmission/AudioEngine.h"
#include "transmission/MidiClipProcessor.h"
#include "transmission/OfflineAudioRenderer.h"
#include "transmission/RoutedAudioGraph.h"
#ifdef TRANSMISSION_NAPI_WITH_JACK
#include "transmission/JackAudioDevice.h"
#endif
#ifdef TRANSMISSION_NAPI_WITH_VST3
#include "transmission/AudioProcessor.h"
#include "transmission/Vst3Processor.h"
#endif
#ifdef TRANSMISSION_NAPI_WITH_JIGDAW
#include "transmission/JigdawProcessor.h"
#endif

#include <node_api.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
// Process-global singletons, intentionally leaked: the slots below are never
// destroyed by static teardown. Hosted plugin binaries crash when their
// module exit runs during exit handlers (too much of the process is already
// gone), on every exit path that skips orderly teardown — including abrupt
// ones like an uncaught JS exception, where the env cleanup hook never runs.
// teardownNativeState() (cleanup hook) and disposeEngine() destroy the
// pointees while the process is fully alive; abrupt exits leak them to the
// OS instead, which reclaims the mappings without running module exit.
std::unique_ptr<transmission::AudioEngine>& nativeEngine() {
    static auto* slot = new std::unique_ptr<transmission::AudioEngine>();
    return *slot;
}
#ifdef TRANSMISSION_NAPI_WITH_JACK
std::unique_ptr<transmission::JackAudioDevice>& nativeJackDevice() {
    static auto* slot = new std::unique_ptr<transmission::JackAudioDevice>();
    return *slot;
}
#endif
std::size_t engineChannels = 2;
std::size_t engineFrames = 1024;
double engineSampleRate = 48000.0;

napi_value undefined(napi_env env) {
    napi_value value;
    napi_get_undefined(env, &value);
    return value;
}

napi_value fail(napi_env env, const char* message) {
    napi_throw_error(env, nullptr, message);
    return nullptr;
}

transmission::AudioEngine* requireEngine(napi_env env) {
    if (!nativeEngine()) {
        fail(env, "Transmission engine has not been created");
        return nullptr;
    }
    return nativeEngine().get();
}

bool getNumber(napi_env env, napi_value object, const char* name, double& value) {
    napi_value property;
    if (napi_get_named_property(env, object, name, &property) != napi_ok) return false;
    return napi_get_value_double(env, property, &value) == napi_ok;
}

bool getBoolean(napi_env env, napi_value object, const char* name, bool& value) {
    napi_value property;
    napi_valuetype type = napi_undefined;
    if (napi_get_named_property(env, object, name, &property) != napi_ok ||
        napi_typeof(env, property, &type) != napi_ok || type != napi_boolean) return false;
    return napi_get_value_bool(env, property, &value) == napi_ok;
}

bool getString(napi_env env, napi_value object, const char* name, std::string& value) {
    napi_value property;
    napi_valuetype type = napi_undefined;
    if (napi_get_named_property(env, object, name, &property) != napi_ok ||
        napi_typeof(env, property, &type) != napi_ok || type != napi_string) return false;
    std::size_t length = 0;
    napi_get_value_string_utf8(env, property, nullptr, 0, &length);
    value.resize(length);
    napi_get_value_string_utf8(env, property, value.data(), length + 1, &length);
    return true;
}

bool getUint32(napi_env env, napi_value value, std::uint32_t& result) {
    napi_valuetype type = napi_undefined;
    if (napi_typeof(env, value, &type) != napi_ok) return false;
    if (type == napi_number) return napi_get_value_uint32(env, value, &result) == napi_ok;
    if (type != napi_string) return false;
    std::size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok) return false;
    std::string text(length, '\0');
    napi_get_value_string_utf8(env, value, text.data(), length + 1, &length);
    if (text.empty()) return false;
    try {
        const auto parsed = std::stoull(text);
        if (parsed > std::numeric_limits<std::uint32_t>::max()) return false;
        result = static_cast<std::uint32_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool getArray(napi_env env, napi_value object, const char* name, napi_value& value) {
    bool isArray = false;
    if (napi_get_named_property(env, object, name, &value) != napi_ok ||
        napi_is_array(env, value, &isArray) != napi_ok) return false;
    return isArray;
}

// Reads one setting from a settings object that may use either the short key
// ("pluginPath", "pluginIri") with a string value, or the full URI key with an
// array value as produced by TransmissionRdf.js settingsObject().
bool readSetting(napi_env env, napi_value node, const char* name, std::string& out) {
    napi_value settings;
    napi_valuetype settingsType = napi_undefined;
    if (napi_get_named_property(env, node, "settings", &settings) != napi_ok ||
        napi_typeof(env, settings, &settingsType) != napi_ok || settingsType != napi_object)
        return false;
    if (getString(env, settings, name, out) && !out.empty()) return true;
    const std::string uriKey = std::string("http://purl.org/stuff/transmissions/") + name;
    napi_value arr;
    if (!getArray(env, settings, uriKey.c_str(), arr)) return false;
    napi_value elem;
    napi_valuetype elemType = napi_undefined;
    if (napi_get_element(env, arr, 0, &elem) != napi_ok ||
        napi_typeof(env, elem, &elemType) != napi_ok || elemType != napi_string)
        return false;
    std::size_t length = 0;
    napi_get_value_string_utf8(env, elem, nullptr, 0, &length);
    out.resize(length);
    napi_get_value_string_utf8(env, elem, out.data(), length + 1, &length);
    return !out.empty();
}

bool readPluginPath(napi_env env, napi_value node, std::string& pluginPath) {
    return readSetting(env, node, "pluginPath", pluginPath);
}

bool isJigdawNode(const std::string& type) {
    return type == "JigdawPlugin" ||
           type == "http://purl.org/stuff/transmissions/JigdawPlugin";
}

bool getObject(napi_env env, napi_value object, const char* name, napi_value& value) {
    napi_valuetype type = napi_undefined;
    return napi_get_named_property(env, object, name, &value) == napi_ok &&
           napi_typeof(env, value, &type) == napi_ok && type == napi_object;
}

napi_value createEngine(napi_env env, napi_callback_info info) {
    napi_value argv[1];
    std::size_t argc = 1;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc > 0) {
        double value = 0.0;
        if (getNumber(env, argv[0], "channels", value) && value > 0) engineChannels = static_cast<std::size_t>(value);
        if (getNumber(env, argv[0], "blockSize", value) && value > 0) engineFrames = static_cast<std::size_t>(value);
        if (getNumber(env, argv[0], "sampleRate", value) && value > 0) engineSampleRate = value;
    }
    nativeEngine() = std::make_unique<transmission::AudioEngine>();
    nativeEngine()->setSampleRate(engineSampleRate);
#ifdef TRANSMISSION_NAPI_WITH_JACK
    std::string deviceName;
    if (argc > 0 && getString(env, argv[0], "device", deviceName) && deviceName == "jack") {
        nativeJackDevice() = std::make_unique<transmission::JackAudioDevice>();
        transmission::AudioDeviceConfig config;
        config.channels = engineChannels;
        config.blockSize = engineFrames;
        config.sampleRate = engineSampleRate;
        getBoolean(env, argv[0], "autoConnect", config.autoConnect);
        if (!nativeEngine()->configureDevice(*nativeJackDevice(), config)) {
            const auto message = nativeJackDevice()->lastError();
            nativeJackDevice().reset();
            nativeEngine().reset();
            return fail(env, message.empty() ? "Unable to configure JACK device" : message.c_str());
        }
    }
#else
    if (argc > 0) {
        std::string deviceName;
        if (getString(env, argv[0], "device", deviceName) && deviceName == "jack") {
            nativeEngine().reset();
            return fail(env, "JACK device requires a JACK-enabled N-API build");
        }
    }
#endif
    return undefined(env);
}

std::vector<std::uint8_t> decodeBase64(const std::string& input) {
    static const std::string chars =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<std::uint8_t> result;
    int val = 0, bits = -8;
    for (const unsigned char c : input) {
        if (c == '=') break;
        const auto pos = chars.find(static_cast<char>(c));
        if (pos == std::string::npos) continue;
        val = (val << 6) + static_cast<int>(pos);
        bits += 6;
        if (bits >= 0) {
            result.push_back(static_cast<std::uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return result;
}

// A graph node's saved plug-in state (base64 in state.component and
// state.controller), empty when it has none.
transmission::ProcessorState readNodeState(napi_env env, napi_value node) {
    transmission::ProcessorState state;
    napi_value stateObj;
    napi_valuetype stateType = napi_undefined;
    if (napi_get_named_property(env, node, "state", &stateObj) == napi_ok &&
        napi_typeof(env, stateObj, &stateType) == napi_ok && stateType == napi_object) {
        std::string componentB64, controllerB64;
        getString(env, stateObj, "component", componentB64);
        getString(env, stateObj, "controller", controllerB64);
        if (!componentB64.empty()) state.component = decodeBase64(componentB64);
        if (!controllerB64.empty()) state.controller = decodeBase64(controllerB64);
    }
    return state;
}

napi_value loadProject(napi_env env, napi_callback_info info) {
    napi_value argv[1];
    std::size_t argc = 1;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    auto* current = requireEngine(env);
    if (!current) return nullptr;
    if (argc < 1) return fail(env, "Compiled project is required");
    napi_value nodes;
    napi_value connections;
    if (!getArray(env, argv[0], "nodes", nodes) || !getArray(env, argv[0], "connections", connections))
        return fail(env, "Compiled project must contain nodes and connections arrays");
    auto routed = std::make_unique<transmission::RoutedAudioGraph>();
    std::uint32_t nodeCount = 0;
    napi_get_array_length(env, nodes, &nodeCount);
    for (std::uint32_t index = 0; index < nodeCount; ++index) {
        napi_value node;
        napi_get_element(env, nodes, index, &node);
        std::string id;
        std::string type;
        if (!getString(env, node, "id", id)) return fail(env, "Native graph node id is required");
        getString(env, node, "type", type);
        std::size_t audioInputs = 0;
        std::size_t audioOutputs = 0;
        napi_value ports;
        double portCount = 0.0;
        if (getObject(env, node, "ports", ports)) {
            if (getNumber(env, ports, "audioInputs", portCount) && portCount >= 0.0)
                audioInputs = static_cast<std::size_t>(portCount);
            if (getNumber(env, ports, "audioOutputs", portCount) && portCount >= 0.0)
                audioOutputs = static_cast<std::size_t>(portCount);
        }
        std::unique_ptr<transmission::AudioProcessor> processor;
        std::string pluginPath;
        readPluginPath(env, node, pluginPath);
        std::string jigdawIri;
        if (isJigdawNode(type) && readSetting(env, node, "pluginIri", jigdawIri)) {
#ifdef TRANSMISSION_NAPI_WITH_JIGDAW
            auto jig = std::make_unique<transmission::JigdawProcessor>();
            std::string jigError;
            if (!jig->initialize(jigdawIri, engineFrames, engineSampleRate, jigError))
                return fail(env, jigError.c_str());
            // The profile is authoritative about the port shape: a project that
            // declared something else is corrected rather than left to fail
            // routing with nothing to say about why.
            audioInputs = jig->topology().audioInputs;
            audioOutputs = jig->topology().audioOutputs;
            processor = std::move(jig);
#else
            return fail(env, "JigDAW graph nodes require a JigDAW-enabled N-API build");
#endif
        } else if (type == std::string("AudioClipNode") ||
                   type == std::string("http://purl.org/stuff/transmissions/AudioClipNode")) {
            auto clip = std::make_unique<transmission::AudioClipProcessor>();
            std::string error;
            if (!pluginPath.empty() && !clip->load(pluginPath, engineSampleRate, error))
                return fail(env, error.c_str());
            processor = std::move(clip);
        } else if (type == std::string("MidiClipNode") ||
                   type == std::string("http://purl.org/stuff/transmissions/MidiClipNode")) {
            auto clip = std::make_unique<transmission::MidiClipProcessor>();
            std::string error;
            if (!pluginPath.empty() && !clip->load(pluginPath, error))
                return fail(env, error.c_str());
            processor = std::move(clip);
        } else if (!pluginPath.empty()) {
#ifdef TRANSMISSION_NAPI_WITH_VST3
            auto vst = std::make_unique<transmission::Vst3Processor>();
            std::string error;
            // Set the saved state before the first activation; the restore below
            // then only reports whether it was accepted.
            const auto initialState = readNodeState(env, node);
            if (!vst->initialize(pluginPath, audioInputs, audioOutputs,
                                 engineFrames, engineSampleRate, error, &initialState))
                return fail(env, error.c_str());
            processor = std::move(vst);
#else
            return fail(env, "VST3 graph nodes require a VST3-enabled N-API build");
#endif
        } else {
            processor = std::make_unique<transmission::PassThroughProcessor>();
        }
        const bool isAudioInput  = type == "AudioInput"  || type == "system-input"  ||
                                   type == "http://purl.org/stuff/transmissions/AudioInput";
        const bool isAudioOutput = type == "AudioOutput" || type == "system-output" ||
                                   type == "http://purl.org/stuff/transmissions/AudioOutput";
        if (isAudioInput || isAudioOutput) {
            audioInputs = engineChannels;
            audioOutputs = engineChannels;
        }
        if (!routed->addNode(id, std::move(processor), audioInputs, audioOutputs))
            return fail(env, "Unable to add native graph node");
        if (isAudioInput && !routed->setExternalAudioInput(id))
            return fail(env, "Unable to configure native audio input endpoint");
        if (isAudioOutput && !routed->setExternalAudioOutput(id))
            return fail(env, "Unable to configure native audio output endpoint");
#ifdef TRANSMISSION_NAPI_WITH_VST3
        napi_value stateObj;
        napi_valuetype stateType = napi_undefined;
        if (napi_get_named_property(env, node, "state", &stateObj) == napi_ok &&
            napi_typeof(env, stateObj, &stateType) == napi_ok && stateType == napi_object) {
            std::string componentB64, controllerB64;
            getString(env, stateObj, "component", componentB64);
            getString(env, stateObj, "controller", controllerB64);
            if (!componentB64.empty() || !controllerB64.empty()) {
                transmission::ProcessorState procState;
                if (!componentB64.empty()) procState.component = decodeBase64(componentB64);
                if (!controllerB64.empty()) procState.controller = decodeBase64(controllerB64);
                std::string stateError;
                if (!routed->restoreProcessorState(id, procState, stateError))
                    fprintf(stderr, "[napi] State restore skipped for %s: %s\n",
                            id.c_str(), stateError.empty() ? "unknown error" : stateError.c_str());
            }
        }
        napi_value paramsArr;
        bool hasParams = false;
        if (napi_get_named_property(env, node, "parameters", &paramsArr) == napi_ok)
            napi_is_array(env, paramsArr, &hasParams);
        if (hasParams) {
            std::uint32_t paramCount = 0;
            napi_get_array_length(env, paramsArr, &paramCount);
            for (std::uint32_t pi = 0; pi < paramCount; ++pi) {
                napi_value param;
                napi_get_element(env, paramsArr, pi, &param);
                double idValue = 0.0, normValue = 0.0;
                if (!getNumber(env, param, "id", idValue) || !getNumber(env, param, "normalizedValue", normValue))
                    continue;
                std::string paramError;
                if (!routed->setParameter(id, static_cast<std::uint32_t>(idValue), normValue, paramError))
                    fprintf(stderr, "[napi] Parameter restore skipped for %s param %u: %s\n",
                            id.c_str(), static_cast<std::uint32_t>(idValue),
                            paramError.empty() ? "unknown error" : paramError.c_str());
            }
        }
#endif
    }
    std::uint32_t connectionCount = 0;
    napi_get_array_length(env, connections, &connectionCount);
    for (std::uint32_t index = 0; index < connectionCount; ++index) {
        napi_value connection;
        napi_get_element(env, connections, index, &connection);
        std::string kind;
        std::string from;
        std::string to;
        if (!getString(env, connection, "kind", kind) || !getString(env, connection, "from", from) ||
            !getString(env, connection, "to", to)) return fail(env, "Invalid native graph connection");
        if (kind == "audio") {
            double fromPortValue = 0.0;
            double toPortValue = 0.0;
            if (!getNumber(env, connection, "fromPort", fromPortValue) ||
                !getNumber(env, connection, "toPort", toPortValue) ||
                fromPortValue < 0.0 || toPortValue < 0.0 ||
                !routed->connect(from, static_cast<std::size_t>(fromPortValue),
                                 to, static_cast<std::size_t>(toPortValue)))
                return fail(env, "Unable to connect native audio graph");
        }
        if (kind == "midi" && !routed->connectMidi(from, to))
            return fail(env, "Unable to connect native MIDI graph");
    }
    if (!current->loadRuntimeGraph("{\"nativeBridge\":true}") ||
        !current->setRoutedAudioGraph(std::move(routed), engineChannels, engineFrames))
        return fail(env, "Unable to load project into native engine");
#ifdef TRANSMISSION_NAPI_WITH_JACK
    if (nativeJackDevice()) {
        auto readStringArray = [&](const char* key) {
            std::vector<std::string> result;
            napi_value meta, arr;
            napi_valuetype metaType = napi_undefined;
            // A property read on an undefined/null receiver throws a V8
            // TypeError that would leak past every status check below and
            // surface at the call boundary instead of a clean failure, so
            // verify the receiver is an object first (same as getObject()).
            if (napi_get_named_property(env, argv[0], "metadata", &meta) != napi_ok ||
                napi_typeof(env, meta, &metaType) != napi_ok || metaType != napi_object)
                return result;
            if (napi_get_named_property(env, meta, key, &arr) != napi_ok) return result;
            bool isArr = false;
            napi_is_array(env, arr, &isArr);
            if (!isArr) return result;
            std::uint32_t len = 0;
            napi_get_array_length(env, arr, &len);
            for (std::uint32_t i = 0; i < len; ++i) {
                napi_value elem;
                napi_get_element(env, arr, i, &elem);
                std::string s;
                char buf[512] = {};
                std::size_t written = 0;
                if (napi_get_value_string_utf8(env, elem, buf, sizeof(buf), &written) == napi_ok)
                    s.assign(buf, written);
                result.push_back(s);
            }
            return result;
        };
        nativeJackDevice()->setNamedConnections(
            readStringArray("systemInputConnections"),
            readStringArray("systemOutputConnections"));
    }
#endif
    return undefined(env);
}

napi_value configureTransport(napi_env env, napi_callback_info info) {
    napi_value argv[1];
    std::size_t argc = 1;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    auto* current = requireEngine(env);
    if (!current || argc < 1) return argc < 1 ? fail(env, "Transport state is required") : nullptr;

    double sampleRate = 0.0;
    if (getNumber(env, argv[0], "sampleRate", sampleRate) && !current->setSampleRate(sampleRate))
        return fail(env, "Unable to configure native sample rate");
    napi_value tempoMap;
    if (napi_get_named_property(env, argv[0], "tempoMap", &tempoMap) == napi_ok) {
        bool isArray = false;
        napi_is_array(env, tempoMap, &isArray);
        if (isArray) {
            std::uint32_t length = 0;
            napi_get_array_length(env, tempoMap, &length);
            for (std::uint32_t index = 0; index < length; ++index) {
                napi_value change;
                double beat = 0.0;
                double bpm = 0.0;
                napi_get_element(env, tempoMap, index, &change);
                if (getNumber(env, change, "beat", beat) && getNumber(env, change, "bpm", bpm))
                    current->setTempo(bpm, beat);
            }
        }
    }
    napi_value loop;
    if (napi_get_named_property(env, argv[0], "loop", &loop) == napi_ok) {
        napi_valuetype loopType = napi_undefined;
        napi_typeof(env, loop, &loopType);
        if (loopType != napi_object) return undefined(env);
        double start = 0.0;
        double end = 0.0;
        bool enabled = true;
        if (getNumber(env, loop, "startBeat", start) && getNumber(env, loop, "endBeat", end)) {
            getBoolean(env, loop, "enabled", enabled);
            current->setLoop(start, end, enabled);
        }
    }
    return undefined(env);
}

napi_value startAudio(napi_env env, napi_callback_info info) {
    (void)info;
    auto* current = requireEngine(env);
    if (!current) return nullptr;
    return current->start() ? undefined(env) : fail(env, "Unable to start native engine");
}

napi_value stopAudio(napi_env env, napi_callback_info info) {
    (void)info;
    auto* current = requireEngine(env);
    if (!current) return nullptr;
    current->stop();
    return undefined(env);
}

napi_value sendMidi(napi_env env, napi_callback_info info) {
    napi_value argv[2];
    std::size_t argc = 2;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    auto* current = requireEngine(env);
    if (!current || argc < 2) return fail(env, "sendMidi requires a node id and event");
    napi_value data;
    bool isArray = false;
    if (napi_get_named_property(env, argv[1], "data", &data) != napi_ok ||
        napi_is_array(env, data, &isArray) != napi_ok || !isArray) return fail(env, "MIDI data must be an array");
    std::uint32_t length = 0;
    napi_get_array_length(env, data, &length);
    if (length == 0 || length > 3) return fail(env, "MIDI event must contain 1 to 3 bytes");
    transmission::MidiEvent event;
    event.size = static_cast<std::uint8_t>(length);
    for (std::uint32_t index = 0; index < length; ++index) {
        napi_value byte;
        std::uint32_t value = 0;
        napi_get_element(env, data, index, &byte);
        if (napi_get_value_uint32(env, byte, &value) != napi_ok || value > 255)
            return fail(env, "MIDI bytes must be integers in [0, 255]");
        if (index < event.data.size()) event.data[index] = static_cast<std::uint8_t>(value);
    }
    double offset = 0.0;
    if (getNumber(env, argv[1], "frameOffset", offset) && offset >= 0.0)
        event.frameOffset = static_cast<std::size_t>(offset);
    if (!current->enqueueMidi(event)) return fail(env, "Native MIDI queue is full");
    return undefined(env);
}

napi_value setParameter(napi_env env, napi_callback_info info) {
    napi_value argv[4];
    std::size_t argc = 4;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    auto* current = requireEngine(env);
    if (!current || argc < 3) return fail(env, "setParameter requires node id, parameter id, and value");

    napi_valuetype nodeType = napi_undefined;
    if (napi_typeof(env, argv[0], &nodeType) != napi_ok || nodeType != napi_string)
        return fail(env, "Parameter node id must be a string");
    std::size_t nodeLength = 0;
    napi_get_value_string_utf8(env, argv[0], nullptr, 0, &nodeLength);
    std::string nodeId(nodeLength, '\0');
    napi_get_value_string_utf8(env, argv[0], nodeId.data(), nodeLength + 1, &nodeLength);

    std::uint32_t parameterId = 0;
    if (!getUint32(env, argv[1], parameterId)) return fail(env, "Parameter id must be a uint32 number or string");
    double value = 0.0;
    if (napi_get_value_double(env, argv[2], &value) != napi_ok || value < 0.0 || value > 1.0)
        return fail(env, "Parameter value must be normalized to [0, 1]");
    std::uint32_t sampleOffset = 0;
    if (argc >= 4) {
        napi_valuetype offsetType = napi_undefined;
        if (napi_typeof(env, argv[3], &offsetType) != napi_ok) return fail(env, "Parameter sample offset is unreadable");
        if (offsetType != napi_undefined && !getUint32(env, argv[3], sampleOffset))
            return fail(env, "Parameter sample offset must be a non-negative integer");
    }
    std::string error;
    if (!current->setParameter(nodeId, parameterId, value, sampleOffset, error))
        return fail(env, error.empty() ? "Unable to set native parameter" : error.c_str());
    return undefined(env);
}

napi_value diagnostics(napi_env env, napi_callback_info info) {
    (void)info;
    auto* current = requireEngine(env);
    if (!current) return nullptr;
    const auto value = current->diagnostics();
    napi_value result;
    napi_create_object(env, &result);
    napi_value number;
#define SET_DIAGNOSTIC(name, field) \
    napi_create_double(env, static_cast<double>(value.field), &number); \
    napi_set_named_property(env, result, name, number)
    SET_DIAGNOSTIC("underruns", underruns);
    SET_DIAGNOSTIC("processedBlocks", processedBlocks);
    SET_DIAGNOSTIC("midiEvents", midiEvents);
    SET_DIAGNOSTIC("renderLateBlocks", renderLateBlocks);
    SET_DIAGNOSTIC("renderQueueDrops", renderQueueDrops);
    SET_DIAGNOSTIC("renderAheadBlocks", renderAheadBlocks);
    SET_DIAGNOSTIC("processingThreads", processingThreads);
    SET_DIAGNOSTIC("averageRenderMicroseconds", averageRenderMicroseconds);
    SET_DIAGNOSTIC("maximumRenderMicroseconds", maximumRenderMicroseconds);
    SET_DIAGNOSTIC("positionBeats", positionBeats);
#undef SET_DIAGNOSTIC
    napi_value boolean;
    napi_get_boolean(env, value.running, &boolean);
    napi_set_named_property(env, result, "running", boolean);
    napi_get_boolean(env, value.graphLoaded, &boolean);
    napi_set_named_property(env, result, "graphLoaded", boolean);
    return result;
}

napi_value getPeaks(napi_env env, napi_callback_info info) {
    (void)info;
    auto* current = requireEngine(env);
    napi_value result, vL, vR;
    napi_create_object(env, &result);
    napi_create_double(env, current ? current->peakL() : 0.0, &vL);
    napi_create_double(env, current ? current->peakR() : 0.0, &vR);
    napi_set_named_property(env, result, "peakL", vL);
    napi_set_named_property(env, result, "peakR", vR);
    return result;
}

napi_value disposeEngine(napi_env env, napi_callback_info info) {
    (void)info;
    nativeEngine().reset();
#ifdef TRANSMISSION_NAPI_WITH_JACK
    nativeJackDevice().reset();
#endif
    return undefined(env);
}

napi_value captureMidi(napi_env env, napi_callback_info info) {
    napi_value argv[2];
    std::size_t argc = 2;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return fail(env, "captureMidi requires a compiled project");

    napi_value nodes, connections;
    if (!getArray(env, argv[0], "nodes", nodes) || !getArray(env, argv[0], "connections", connections))
        return fail(env, "captureMidi: compiled project must contain nodes and connections arrays");

    double durationBeats = 64.0;
    double tempo = 120.0;
    double captureSampleRate = engineSampleRate;
    double captureBlockSize = 512.0;
    if (argc >= 2) {
        getNumber(env, argv[1], "durationBeats", durationBeats);
        getNumber(env, argv[1], "tempo", tempo);
        getNumber(env, argv[1], "sampleRate", captureSampleRate);
        getNumber(env, argv[1], "blockSize", captureBlockSize);
    }
    if (durationBeats <= 0.0 || tempo <= 0.0 || captureSampleRate <= 0.0 || captureBlockSize < 1.0)
        return fail(env, "captureMidi: invalid options");
    const std::size_t blockSz = static_cast<std::size_t>(captureBlockSize);
    constexpr std::size_t capChannels = 2;

    auto routed = std::make_unique<transmission::RoutedAudioGraph>();
    std::vector<std::string> nodeIds;

    std::uint32_t nodeCount = 0;
    napi_get_array_length(env, nodes, &nodeCount);
    for (std::uint32_t index = 0; index < nodeCount; ++index) {
        napi_value node;
        napi_get_element(env, nodes, index, &node);
        std::string id, type;
        if (!getString(env, node, "id", id)) return fail(env, "captureMidi: node id is required");
        getString(env, node, "type", type);
        std::size_t audioInputs = 0, audioOutputs = 0;
        napi_value ports;
        double portCount = 0.0;
        if (getObject(env, node, "ports", ports)) {
            if (getNumber(env, ports, "audioInputs", portCount) && portCount >= 0.0)
                audioInputs = static_cast<std::size_t>(portCount);
            if (getNumber(env, ports, "audioOutputs", portCount) && portCount >= 0.0)
                audioOutputs = static_cast<std::size_t>(portCount);
        }
        std::unique_ptr<transmission::AudioProcessor> processor;
        std::string pluginPath;
        readPluginPath(env, node, pluginPath);
        std::string jigdawIri;
        if (isJigdawNode(type) && readSetting(env, node, "pluginIri", jigdawIri)) {
#ifdef TRANSMISSION_NAPI_WITH_JIGDAW
            auto jig = std::make_unique<transmission::JigdawProcessor>();
            std::string jigError;
            if (!jig->initialize(jigdawIri, blockSz, captureSampleRate, jigError))
                return fail(env, jigError.c_str());
            // The profile is authoritative about the port shape: a project that
            // declared something else is corrected rather than left to fail
            // routing with nothing to say about why.
            audioInputs = jig->topology().audioInputs;
            audioOutputs = jig->topology().audioOutputs;
            processor = std::move(jig);
#else
            return fail(env, "JigDAW graph nodes require a JigDAW-enabled N-API build");
#endif
        } else if (!pluginPath.empty()) {
#ifdef TRANSMISSION_NAPI_WITH_VST3
            auto vst = std::make_unique<transmission::Vst3Processor>();
            std::string vstError;
            const auto initialState = readNodeState(env, node);
            if (!vst->initialize(pluginPath, audioInputs, audioOutputs, blockSz, captureSampleRate, vstError,
                                 &initialState))
                return fail(env, vstError.c_str());
            processor = std::move(vst);
#else
            return fail(env, "VST3 graph nodes require a VST3-enabled N-API build");
#endif
        } else {
            processor = std::make_unique<transmission::PassThroughProcessor>();
        }
        if (type == "AudioInput" || type == "AudioOutput" ||
            type == "system-input" || type == "system-output") {
            audioInputs = capChannels;
            audioOutputs = capChannels;
        }
        if (!routed->addNode(id, std::move(processor), audioInputs, audioOutputs))
            return fail(env, "captureMidi: unable to add node");
        if ((type == "AudioInput" || type == "system-input") && !routed->setExternalAudioInput(id))
            return fail(env, "captureMidi: unable to configure audio input");
        if ((type == "AudioOutput" || type == "system-output") && !routed->setExternalAudioOutput(id))
            return fail(env, "captureMidi: unable to configure audio output");
#ifdef TRANSMISSION_NAPI_WITH_VST3
        napi_value stateObj;
        napi_valuetype stateType = napi_undefined;
        if (napi_get_named_property(env, node, "state", &stateObj) == napi_ok &&
            napi_typeof(env, stateObj, &stateType) == napi_ok && stateType == napi_object) {
            std::string componentB64, controllerB64;
            getString(env, stateObj, "component", componentB64);
            getString(env, stateObj, "controller", controllerB64);
            if (!componentB64.empty() || !controllerB64.empty()) {
                transmission::ProcessorState procState;
                if (!componentB64.empty()) procState.component = decodeBase64(componentB64);
                if (!controllerB64.empty()) procState.controller = decodeBase64(controllerB64);
                std::string stateError;
                if (!routed->restoreProcessorState(id, procState, stateError))
                    return fail(env, stateError.empty() ? "captureMidi: unable to restore state" : stateError.c_str());
            }
        }
        napi_value paramsArr;
        bool hasParams = false;
        if (napi_get_named_property(env, node, "parameters", &paramsArr) == napi_ok)
            napi_is_array(env, paramsArr, &hasParams);
        if (hasParams) {
            std::uint32_t paramCount = 0;
            napi_get_array_length(env, paramsArr, &paramCount);
            for (std::uint32_t pi = 0; pi < paramCount; ++pi) {
                napi_value param;
                napi_get_element(env, paramsArr, pi, &param);
                double idValue = 0.0, normValue = 0.0;
                if (!getNumber(env, param, "id", idValue) || !getNumber(env, param, "normalizedValue", normValue))
                    continue;
                std::string paramError;
                if (!routed->setParameter(id, static_cast<std::uint32_t>(idValue), normValue, paramError))
                    return fail(env, paramError.empty() ? "captureMidi: unable to set parameter" : paramError.c_str());
            }
        }
#endif
        nodeIds.push_back(std::move(id));
    }

    std::uint32_t connectionCount = 0;
    napi_get_array_length(env, connections, &connectionCount);
    for (std::uint32_t index = 0; index < connectionCount; ++index) {
        napi_value connection;
        napi_get_element(env, connections, index, &connection);
        std::string kind, from, to;
        if (!getString(env, connection, "kind", kind) || !getString(env, connection, "from", from) ||
            !getString(env, connection, "to", to)) return fail(env, "captureMidi: invalid connection");
        if (kind == "audio") {
            double fromPort = 0.0, toPort = 0.0;
            if (!getNumber(env, connection, "fromPort", fromPort) ||
                !getNumber(env, connection, "toPort", toPort) ||
                fromPort < 0.0 || toPort < 0.0 ||
                !routed->connect(from, static_cast<std::size_t>(fromPort),
                                 to, static_cast<std::size_t>(toPort)))
                return fail(env, "captureMidi: unable to connect audio");
        }
        if (kind == "midi" && !routed->connectMidi(from, to))
            return fail(env, "captureMidi: unable to connect MIDI");
    }

    if (!routed->prepare(capChannels, blockSz))
        return fail(env, "captureMidi: unable to prepare graph");

    const double beatsPerBlock = static_cast<double>(blockSz) * tempo / (60.0 * captureSampleRate);
    const auto totalBlocks = static_cast<std::uint64_t>(std::ceil(durationBeats / beatsPerBlock));

    std::vector<float> inputBuf(capChannels * blockSz, 0.0f);
    std::vector<float> outputBuf(capChannels * blockSz, 0.0f);
    std::vector<const float*> inputPtrs(capChannels);
    std::vector<float*> outputPtrs(capChannels);
    for (std::size_t ch = 0; ch < capChannels; ++ch) {
        inputPtrs[ch] = inputBuf.data() + ch * blockSz;
        outputPtrs[ch] = outputBuf.data() + ch * blockSz;
    }

    struct CapturedEvent {
        std::string nodeId;
        double beatPosition;
        std::uint8_t status, data1, data2;
    };
    std::vector<CapturedEvent> captured;
    std::array<transmission::MidiEvent, transmission::maxMidiEventsPerBlock> midiBuffer{};

    double beat = 0.0;
    for (std::uint64_t block = 0; block < totalBlocks; ++block) {
        routed->setProcessContext({beat, tempo, true});
        routed->process(inputPtrs.data(), outputPtrs.data(), capChannels, blockSz);
        for (const auto& nodeId : nodeIds) {
            const auto count = routed->copyNodeMidiOutput(nodeId, midiBuffer.data(), midiBuffer.size());
            for (std::size_t i = 0; i < count; ++i) {
                const auto& ev = midiBuffer[i];
                if (ev.size == 0 || (ev.data[0] & 0x80U) == 0) continue;
                const double evBeat = beat + static_cast<double>(ev.frameOffset) * tempo / (60.0 * captureSampleRate);
                if (evBeat > durationBeats) continue;
                captured.push_back({nodeId, evBeat, ev.data[0],
                    ev.size > 1 ? ev.data[1] : std::uint8_t{0},
                    ev.size > 2 ? ev.data[2] : std::uint8_t{0}});
            }
        }
        beat += beatsPerBlock;
    }

    napi_value result;
    napi_create_array_with_length(env, static_cast<std::uint32_t>(captured.size()), &result);
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(captured.size()); ++i) {
        const auto& ev = captured[i];
        napi_value obj, val;
        napi_create_object(env, &obj);
        napi_create_string_utf8(env, ev.nodeId.c_str(), ev.nodeId.size(), &val);
        napi_set_named_property(env, obj, "nodeId", val);
        napi_create_double(env, ev.beatPosition, &val);
        napi_set_named_property(env, obj, "beatPosition", val);
        napi_create_uint32(env, ev.status, &val);
        napi_set_named_property(env, obj, "status", val);
        napi_create_uint32(env, ev.data1, &val);
        napi_set_named_property(env, obj, "data1", val);
        napi_create_uint32(env, ev.data2, &val);
        napi_set_named_property(env, obj, "data2", val);
        napi_set_element(env, result, i, obj);
    }
    return result;
}

transmission::RuntimeNodeKind snapshotKindForType(const std::string& type) {
    using transmission::RuntimeNodeKind;
    if (isJigdawNode(type)) return RuntimeNodeKind::JigdawPlugin;
    if (type == "AudioClipNode" ||
        type == "http://purl.org/stuff/transmissions/AudioClipNode") return RuntimeNodeKind::AudioClip;
    if (type == "MidiClipNode" ||
        type == "http://purl.org/stuff/transmissions/MidiClipNode") return RuntimeNodeKind::MidiClip;
    if (type == "MidiInput" ||
        type == "http://purl.org/stuff/transmissions/MidiInput") return RuntimeNodeKind::MidiInput;
    if (type == "MidiOutput" ||
        type == "http://purl.org/stuff/transmissions/MidiOutput") return RuntimeNodeKind::MidiOutput;
    if (type == "AudioInput" || type == "system-input" ||
        type == "http://purl.org/stuff/transmissions/AudioInput") return RuntimeNodeKind::SystemInput;
    if (type == "AudioOutput" || type == "system-output" ||
        type == "http://purl.org/stuff/transmissions/AudioOutput") return RuntimeNodeKind::SystemOutput;
    return RuntimeNodeKind::Plugin;
}

// Processor dispatch mirrors uiProcessorFactory() in native_graph_ui_main.cpp:
// kind selects the processor family, and a Plugin node with a resource path
// hosts it (VST3/JigDAW/clip) while one without stays a pass-through.
std::unique_ptr<transmission::AudioProcessor> makeSnapshotProcessor(
    const transmission::RuntimeGraphNode& node,
    const transmission::AudioDeviceConfig& config, std::string& error) {
    using transmission::RuntimeNodeKind;
    if (node.kind == RuntimeNodeKind::MidiInput || node.kind == RuntimeNodeKind::MidiOutput)
        return std::make_unique<transmission::MidiEndpointProcessor>();
    if (node.kind == RuntimeNodeKind::AudioClip) {
        auto proc = std::make_unique<transmission::AudioClipProcessor>();
        if (!proc->load(node.pluginPath, config.sampleRate, error)) return nullptr;
        return proc;
    }
    if (node.kind == RuntimeNodeKind::MidiClip) {
        auto proc = std::make_unique<transmission::MidiClipProcessor>();
        if (!proc->load(node.pluginPath, error)) return nullptr;
        return proc;
    }
    if (node.kind == RuntimeNodeKind::JigdawPlugin) {
#ifdef TRANSMISSION_NAPI_WITH_JIGDAW
        auto processor = std::make_unique<transmission::JigdawProcessor>();
        if (!processor->initialize(node.pluginPath, config.blockSize,
                                   config.sampleRate, error,
                                   node.jigdawAssetOverridePaths))
            return nullptr;
        return processor;
#else
        error = "JigDAW graph nodes require a JigDAW-enabled N-API build";
        return nullptr;
#endif
    }
    if (node.kind != RuntimeNodeKind::Plugin || node.pluginPath.empty())
        return std::make_unique<transmission::PassThroughProcessor>();
#ifdef TRANSMISSION_NAPI_WITH_VST3
    auto processor = std::make_unique<transmission::Vst3Processor>();
    // The compiler restores node.state next; setting it before the first
    // activation lets a plug-in that reads its controls on activate see it.
    if (!processor->initialize(node.pluginPath, node.audioInputs, node.audioOutputs,
                               config.blockSize, config.sampleRate, error, &node.state))
        return nullptr;
    return processor;
#else
    error = "VST3 graph nodes require a VST3-enabled N-API build";
    return nullptr;
#endif
}

// Offline bounce of a compiled project to a WAV file. Synchronous like
// captureMidi: rendering runs on the caller's thread (never the audio
// callback), so long renders block the event loop — the caller bounds
// totalBeats. No audio device is involved and no engine is required.
napi_value renderAudio(napi_env env, napi_callback_info info) {
    napi_value argv[2];
    std::size_t argc = 2;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return fail(env, "renderAudio requires a compiled project");
    napi_value nodes, connections;
    if (!getArray(env, argv[0], "nodes", nodes) || !getArray(env, argv[0], "connections", connections))
        return fail(env, "renderAudio: compiled project must contain nodes and connections arrays");

    std::string outputPath;
    double sampleRate = 48000.0, blockSize = 1024.0, tempo = 120.0, totalBeats = 0.0;
    double loopStart = 0.0, loopEnd = 0.0;
    bool loopEnabled = false;
    const napi_value options = argc >= 2 ? argv[1] : nullptr;
    if (options != nullptr) {
        getString(env, options, "outputPath", outputPath);
        getNumber(env, options, "sampleRate", sampleRate);
        getNumber(env, options, "blockSize", blockSize);
        getNumber(env, options, "tempo", tempo);
        getNumber(env, options, "totalBeats", totalBeats);
        napi_value loop;
        if (getObject(env, options, "loop", loop)) {
            double start = 0.0, end = 0.0;
            if (getNumber(env, loop, "startBeat", start) && getNumber(env, loop, "endBeat", end) &&
                start >= 0.0 && end > start) {
                loopStart = start;
                loopEnd = end;
                loopEnabled = true;
            }
        }
    }
    if (outputPath.empty()) return fail(env, "renderAudio: outputPath is required");
    if (sampleRate <= 0.0 || blockSize < 1.0 || tempo <= 0.0 || totalBeats <= 0.0)
        return fail(env, "renderAudio: invalid options");

    transmission::RuntimeGraphSnapshot snapshot;
    std::uint32_t nodeCount = 0;
    napi_get_array_length(env, nodes, &nodeCount);
    for (std::uint32_t index = 0; index < nodeCount; ++index) {
        napi_value node;
        napi_get_element(env, nodes, index, &node);
        std::string id, type;
        if (!getString(env, node, "id", id)) return fail(env, "renderAudio: node id is required");
        getString(env, node, "type", type);
        transmission::RuntimeGraphNode snapshotNode;
        snapshotNode.id = id;
        snapshotNode.kind = snapshotKindForType(type);
        if (snapshotNode.kind == transmission::RuntimeNodeKind::JigdawPlugin) {
            if (!readSetting(env, node, "pluginIri", snapshotNode.pluginPath))
                return fail(env, "renderAudio: JigDAW node pluginIri is required");
        } else {
            readPluginPath(env, node, snapshotNode.pluginPath);
        }
        napi_value ports;
        double portCount = 0.0;
        if (getObject(env, node, "ports", ports)) {
            if (getNumber(env, ports, "audioInputs", portCount) && portCount >= 0.0)
                snapshotNode.audioInputs = static_cast<std::size_t>(portCount);
            if (getNumber(env, ports, "audioOutputs", portCount) && portCount >= 0.0)
                snapshotNode.audioOutputs = static_cast<std::size_t>(portCount);
        }
        napi_value paramsArr;
        bool hasParams = false;
        if (napi_get_named_property(env, node, "parameters", &paramsArr) == napi_ok)
            napi_is_array(env, paramsArr, &hasParams);
        if (hasParams) {
            std::uint32_t paramCount = 0;
            napi_get_array_length(env, paramsArr, &paramCount);
            for (std::uint32_t pi = 0; pi < paramCount; ++pi) {
                napi_value param;
                napi_get_element(env, paramsArr, pi, &param);
                double idValue = 0.0, normValue = 0.0;
                if (!getNumber(env, param, "id", idValue) || !getNumber(env, param, "normalizedValue", normValue) ||
                    idValue < 0.0 || normValue < 0.0 || normValue > 1.0)
                    return fail(env, "renderAudio: invalid node parameter");
                snapshotNode.parameters.push_back(
                    {static_cast<std::uint32_t>(idValue), normValue});
            }
        }
        napi_value stateObj;
        napi_valuetype stateType = napi_undefined;
        if (napi_get_named_property(env, node, "state", &stateObj) == napi_ok &&
            napi_typeof(env, stateObj, &stateType) == napi_ok && stateType == napi_object) {
            std::string componentB64, controllerB64;
            getString(env, stateObj, "component", componentB64);
            getString(env, stateObj, "controller", controllerB64);
            if (!componentB64.empty()) snapshotNode.state.component = decodeBase64(componentB64);
            if (!controllerB64.empty()) snapshotNode.state.controller = decodeBase64(controllerB64);
        }
        snapshot.nodes.push_back(std::move(snapshotNode));
    }

    const auto noPort = std::numeric_limits<std::size_t>::max();
    std::uint32_t connectionCount = 0;
    napi_get_array_length(env, connections, &connectionCount);
    for (std::uint32_t index = 0; index < connectionCount; ++index) {
        napi_value connection;
        napi_get_element(env, connections, index, &connection);
        std::string kind, from, to;
        if (!getString(env, connection, "kind", kind) || !getString(env, connection, "from", from) ||
            !getString(env, connection, "to", to)) return fail(env, "renderAudio: invalid connection");
        if (kind != "audio" && kind != "midi") return fail(env, "renderAudio: invalid connection");
        double fromPort = -1.0, toPort = -1.0;
        getNumber(env, connection, "fromPort", fromPort);
        getNumber(env, connection, "toPort", toPort);
        snapshot.connections.push_back({
            from, to,
            kind == "audio" ? transmission::RuntimeConnectionKind::Audio
                            : transmission::RuntimeConnectionKind::Midi,
            fromPort < 0.0 ? noPort : static_cast<std::size_t>(fromPort),
            toPort < 0.0 ? noPort : static_cast<std::size_t>(toPort)});
    }

    if (options != nullptr) {
        napi_value arrangement, clipsArr;
        bool hasClips = false;
        if (getObject(env, options, "arrangement", arrangement) &&
            napi_get_named_property(env, arrangement, "midiClips", &clipsArr) == napi_ok)
            napi_is_array(env, clipsArr, &hasClips);
        if (hasClips) {
            std::uint32_t clipCount = 0;
            napi_get_array_length(env, clipsArr, &clipCount);
            for (std::uint32_t ci = 0; ci < clipCount; ++ci) {
                napi_value clip;
                napi_get_element(env, clipsArr, ci, &clip);
                std::string target;
                double clipStart = 0.0;
                napi_value notesArr;
                bool hasNotes = false;
                if (!getString(env, clip, "targetNodeId", target) ||
                    !getNumber(env, clip, "startBeat", clipStart) || clipStart < 0.0 ||
                    napi_get_named_property(env, clip, "notes", &notesArr) != napi_ok ||
                    (napi_is_array(env, notesArr, &hasNotes), !hasNotes))
                    return fail(env, "renderAudio: invalid MIDI clip");
                std::uint32_t noteCount = 0;
                napi_get_array_length(env, notesArr, &noteCount);
                for (std::uint32_t ni = 0; ni < noteCount; ++ni) {
                    napi_value note;
                    napi_get_element(env, notesArr, ni, &note);
                    double start = 0.0, duration = 0.0, pitch = 0.0, velocity = 0.0, channel = 0.0;
                    if (!getNumber(env, note, "startBeat", start) || start < 0.0 ||
                        !getNumber(env, note, "durationBeats", duration) || duration <= 0.0 ||
                        !getNumber(env, note, "pitch", pitch) || pitch < 0.0 || pitch > 127.0 ||
                        !getNumber(env, note, "velocity", velocity) || velocity < 0.0 || velocity > 127.0)
                        return fail(env, "renderAudio: invalid MIDI note");
                    getNumber(env, note, "channel", channel);
                    if (channel < 0.0 || channel > 15.0) channel = 0.0;
                    const auto status = static_cast<std::uint8_t>(0x90U | static_cast<std::uint8_t>(channel));
                    const auto noteOff = static_cast<std::uint8_t>(0x80U | static_cast<std::uint8_t>(channel));
                    // Same note on/off recipe as runtimeSnapshot() in the GTK editor.
                    snapshot.scheduledMidiEvents.push_back(
                        {target, clipStart + start,
                         {status, static_cast<std::uint8_t>(pitch), static_cast<std::uint8_t>(velocity)}});
                    snapshot.scheduledMidiEvents.push_back(
                        {target, clipStart + start + duration, {noteOff, static_cast<std::uint8_t>(pitch), 0}});
                }
            }
        }
        napi_value metadata, mappingsArr;
        bool hasMappings = false;
        if (getObject(env, argv[0], "metadata", metadata) &&
            napi_get_named_property(env, metadata, "midiMappings", &mappingsArr) == napi_ok)
            napi_is_array(env, mappingsArr, &hasMappings);
        if (hasMappings) {
            std::uint32_t mappingCount = 0;
            napi_get_array_length(env, mappingsArr, &mappingCount);
            for (std::uint32_t mi = 0; mi < mappingCount; ++mi) {
                napi_value mapping;
                napi_get_element(env, mappingsArr, mi, &mapping);
                std::string target;
                double parameterId = -1.0, channel = -1.0, controller = -1.0;
                bool consume = true;
                napi_value consumeVal;
                if (!getString(env, mapping, "targetNodeId", target) ||
                    !getNumber(env, mapping, "parameterId", parameterId) || parameterId < 0.0 ||
                    !getNumber(env, mapping, "controller", controller) || controller < 0.0 || controller > 127.0)
                    return fail(env, "renderAudio: invalid MIDI mapping");
                getNumber(env, mapping, "channel", channel);
                if (channel < -1.0 || channel > 15.0) return fail(env, "renderAudio: invalid MIDI mapping");
                if (napi_get_named_property(env, mapping, "consume", &consumeVal) == napi_ok) {
                    bool consumeBool = true;
                    if (napi_get_value_bool(env, consumeVal, &consumeBool) == napi_ok) consume = consumeBool;
                }
                snapshot.midiParameterMappings.push_back(
                    {target, static_cast<std::uint32_t>(parameterId),
                     static_cast<int>(channel), static_cast<std::uint8_t>(controller), consume});
            }
        }
    }

    transmission::RuntimeProcessorFactory factory = [](const transmission::RuntimeGraphNode& node,
                                                       const transmission::AudioDeviceConfig& config,
                                                       std::string& error) {
        return makeSnapshotProcessor(node, config, error);
    };
    transmission::OfflineAudioRenderer renderer(factory);
    transmission::OfflineRenderOptions renderOptions;
    renderOptions.outputPath = outputPath;
    renderOptions.channels = 2;
    renderOptions.blockSize = static_cast<std::size_t>(blockSize);
    renderOptions.sampleRate = sampleRate;
    renderOptions.totalFrames =
        static_cast<std::uint64_t>(std::ceil(totalBeats * 60.0 * sampleRate / tempo));
    renderOptions.tempo = tempo;
    renderOptions.loopStartBeat = loopStart;
    renderOptions.loopEndBeat = loopEnabled ? loopEnd : totalBeats;
    renderOptions.loopEnabled = loopEnabled;
    transmission::OfflineRenderResult renderResult;
    std::string renderError;
    if (!renderer.renderWave(snapshot, renderOptions, renderResult, renderError))
        return fail(env, renderError.empty() ? "renderAudio: offline render failed" : renderError.c_str());

    napi_value result, value;
    napi_create_object(env, &result);
    napi_create_string_utf8(env, outputPath.c_str(), outputPath.size(), &value);
    napi_set_named_property(env, result, "outputPath", value);
    napi_create_int64(env, static_cast<std::int64_t>(renderResult.framesWritten), &value);
    napi_set_named_property(env, result, "framesWritten", value);
    napi_create_double(env, renderResult.peak, &value);
    napi_set_named_property(env, result, "peak", value);
    return result;
}
} // namespace

// Tear the engine down while the process is still fully alive. The engine
// and device are process-global singletons, and destroying them from static
// destructors at exit crashes inside hosted plugin binaries (their module
// exit runs after too much of the process is already gone). The cleanup hook
// runs at environment teardown on every exit path, explicit dispose or not;
// resetting an already-disposed null is a no-op.
void teardownNativeState(void*) {
    nativeEngine().reset();
#ifdef TRANSMISSION_NAPI_WITH_JACK
    nativeJackDevice().reset();
#endif
}

NAPI_MODULE_INIT() {
    const std::array<napi_property_descriptor, 12> properties{{
        {"createEngine", nullptr, createEngine, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"loadProject", nullptr, loadProject, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"configureTransport", nullptr, configureTransport, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startAudio", nullptr, startAudio, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopAudio", nullptr, stopAudio, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendMidi", nullptr, sendMidi, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setParameter", nullptr, setParameter, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getDiagnostics", nullptr, diagnostics, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getPeaks", nullptr, getPeaks, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"disposeEngine", nullptr, disposeEngine, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"captureMidi", nullptr, captureMidi, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"renderAudio", nullptr, renderAudio, nullptr, nullptr, nullptr, napi_default, nullptr},
    }};
    napi_define_properties(env, exports, properties.size(), properties.data());
    napi_add_env_cleanup_hook(env, teardownNativeState, nullptr);
    return exports;
}
