// The Linux run loop a VST3 host hands its plug-ins (Vst3HostContext.h):
// unregistering removes every descriptor of a handler, may happen inside the
// handler's own callback, and no callback reaches a handler once unregistering
// has returned, since the plug-in may destroy it then.

#include "../src/Vst3HostContext.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>

#include <unistd.h>

namespace {

using Steinberg::Linux::FileDescriptor;
using Steinberg::Linux::IEventHandler;
using Steinberg::Linux::IRunLoop;
using Steinberg::Linux::ITimerHandler;

// Not reference counted: the tests own the handlers.
template <class Interface>
struct Handler : Interface {
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** obj) override {
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }
};

struct FdHandler : Handler<IEventHandler> {
    IRunLoop* loop = nullptr;
    std::atomic<int> calls{0};
    std::atomic<bool> destroyed{false};
    bool unregisterInside = false;

    void PLUGIN_API onFDIsSet(FileDescriptor) override {
        assert(! destroyed.load());     // called after unregistering returned
        if (unregisterInside && calls.load() == 0)
            assert(loop->unregisterEventHandler(this) == Steinberg::kResultTrue);
        ++calls;
    }
};

struct TimerHandler : Handler<ITimerHandler> {
    IRunLoop* loop = nullptr;
    std::atomic<int> calls{0};

    void PLUGIN_API onTimer() override {
        if (calls.load() == 0)
            assert(loop->unregisterTimer(this) == Steinberg::kResultTrue);
        ++calls;
    }
};

struct Pipe {
    int read = -1, write = -1;
    Pipe() {
        int fds[2];
        assert(::pipe(fds) == 0);
        read = fds[0];
        write = fds[1];
        assert(::write(write, "x", 1) == 1);  // stays readable: nothing reads it
    }
    ~Pipe() { ::close(read); ::close(write); }
};

IRunLoop* runLoopOf(transmission::Vst3HostContext& context) {
    IRunLoop* loop = nullptr;
    assert(context.queryInterface(IRunLoop::iid, reinterpret_cast<void**>(&loop)) == Steinberg::kResultTrue);
    loop->release();
    return loop;
}

bool waitFor(const std::atomic<int>& calls, int atLeast) {
    for (int k = 0; k < 2000 && calls.load() < atLeast; ++k)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return calls.load() >= atLeast;
}

void testUnregisterRemovesEveryDescriptor() {
    transmission::Vst3HostContext context;
    auto* loop = runLoopOf(context);
    Pipe a, b;
    FdHandler handler;
    assert(loop->registerEventHandler(&handler, a.read) == Steinberg::kResultTrue);
    assert(loop->registerEventHandler(&handler, b.read) == Steinberg::kResultTrue);
    assert(waitFor(handler.calls, 2));
    assert(loop->unregisterEventHandler(&handler) == Steinberg::kResultTrue);
    handler.destroyed = true;
    // Both descriptors went: there is nothing left to remove.
    assert(loop->unregisterEventHandler(&handler) == Steinberg::kInvalidArgument);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    context.shutdown();
}

void testUnregisterInsideTheCallback() {
    transmission::Vst3HostContext context;
    auto* loop = runLoopOf(context);
    Pipe pipe;
    FdHandler handler;
    handler.loop = loop;
    handler.unregisterInside = true;
    assert(loop->registerEventHandler(&handler, pipe.read) == Steinberg::kResultTrue);
    assert(waitFor(handler.calls, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(handler.calls.load() == 1);   // still readable, but no longer registered

    TimerHandler timer;
    timer.loop = loop;
    assert(loop->registerTimer(&timer, 1) == Steinberg::kResultTrue);
    assert(waitFor(timer.calls, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(timer.calls.load() == 1);
    context.shutdown();
}

void testNoCallbackAfterUnregistering() {
    transmission::Vst3HostContext context;
    auto* loop = runLoopOf(context);
    Pipe pipe;
    for (int round = 0; round < 300; ++round) {
        FdHandler handler;
        assert(loop->registerEventHandler(&handler, pipe.read) == Steinberg::kResultTrue);
        if (round % 3 == 0) waitFor(handler.calls, 1);
        assert(loop->unregisterEventHandler(&handler) == Steinberg::kResultTrue);
        handler.destroyed = true;   // what the plug-in may now do to it
        std::this_thread::yield();
    }
    context.shutdown();
}

}  // namespace

int main() {
    ::alarm(60);    // a deadlock fails the test instead of hanging it
    testUnregisterRemovesEveryDescriptor();
    testUnregisterInsideTheCallback();
    testNoCallbackAfterUnregistering();
    std::puts("Vst3HostContextTest passed");
    return 0;
}
