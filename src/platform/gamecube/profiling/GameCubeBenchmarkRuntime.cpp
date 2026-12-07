#include "platform/gamecube/profiling/GameCubeBenchmarkRuntime.hpp"
#include <gccore.h>
#include <ogc/lwp_watchdog.h>

namespace helengine::gamecube {
namespace {
GameCubeBenchmarkViState Vi;
GameCubeBenchmarkClockGuard Clock;
std::atomic<VIRetraceCallback> Previous{nullptr};
bool Registered = false;
static_assert(std::atomic<VIRetraceCallback>::is_always_lock_free, "VI callback pointer must be lock-free");
/// The IRQ touches only aligned32bit state (including the PPC32 callback pointer), then preserves the prior handler.
void ObserveRetrace(u32 retrace) {
    Vi.Observe(retrace);
    const auto previous = Previous.load(std::memory_order_acquire);
    if (previous != nullptr) previous(retrace);
}
/// Keeps installation plus the returned previous-pointer publication atomic with respect to VI interrupts.
class IrqScope final {
public:
    IrqScope() : Saved(IRQ_Disable()) {}
    ~IrqScope() { IRQ_Restore(Saved); }
    IrqScope(const IrqScope&) = delete;
    IrqScope& operator=(const IrqScope&) = delete;
private:
    u32 Saved;
};
void RestoreCallback() {
    if (!Registered) return;
    IrqScope irq;
    VIDEO_SetPostRetraceCallback(Previous.load(std::memory_order_acquire));
    Previous.store(nullptr, std::memory_order_release);
    Registered = false;
}
}
GameCubeActiveBenchmark& ActiveGameCubeBenchmark() {
    static GameCubeActiveBenchmark recorder({GC_BENCH_SCENE,GC_BENCH_SCENE_GUID,GC_BENCH_CAPTURE_ID,
        GC_BENCH_WARMUP_FRAMES,GC_BENCH_MEASURED_FRAMES,GC_BENCH_ITERATION});
    return recorder;
}
bool InitializeGameCubeBenchmark(std::uint32_t bootMemory, std::uint32_t busClock) {
    auto& recorder = ActiveGameCubeBenchmark();
    if (Registered) { recorder.CancelIncomplete(); return false; }
    if (!recorder.IsDone()) recorder.SetMemory(bootMemory,busClock);
    if (recorder.IsDone()) { (void)recorder.Emit(&EmitGameCubeBenchmarkTty,nullptr); return false; }
    {
        IrqScope irq;
        const auto old = VIDEO_SetPostRetraceCallback(&ObserveRetrace);
        if (old == &ObserveRetrace) {
            VIDEO_SetPostRetraceCallback(old);
            recorder.CancelIncomplete();
        } else {
            Previous.store(old,std::memory_order_release);
            Registered = true;
        }
    }
    if (Registered) (void)GameCubeBenchmarkMicroseconds();
    if (recorder.IsDone()) {
        RestoreCallback();
        (void)recorder.Emit(&EmitGameCubeBenchmarkTty,nullptr);
        return false;
    }
    return Registered;
}
void ShutdownGameCubeBenchmark() {
    RestoreCallback();
    auto& recorder = ActiveGameCubeBenchmark();
    if (!recorder.IsDone()) recorder.CancelIncomplete();
    if (!recorder.WasExported()) (void)recorder.Emit(&EmitGameCubeBenchmarkTty,nullptr);
}
GameCubeBenchmarkLifetime::GameCubeBenchmarkLifetime(std::uint32_t bootMemory,std::uint32_t busClock)
    : Ready(InitializeGameCubeBenchmark(bootMemory,busClock)) {}
GameCubeBenchmarkLifetime::~GameCubeBenchmarkLifetime() {
    // A rejected second lifetime must never uninstall another live owner's callback.
    if (Ready) ShutdownGameCubeBenchmark();
}
GameCubeBenchmarkViState::Snapshot GameCubeBenchmarkVi() { return Vi.Read(); }
std::uint64_t GameCubeBenchmarkMicroseconds() {
    const auto ticks = gettime();
    const auto vi = Vi.Read();
    auto& recorder = ActiveGameCubeBenchmark();
    if (!Registered || !Clock.Observe(ticks,vi.Count,vi.Seen)) recorder.ClockFault();
    return GameCubeBenchmarkTicksToMicroseconds(ticks);
}
bool EmitGameCubeBenchmarkTty(void*,const char* text) {
    auto& recorder = ActiveGameCubeBenchmark();
    if (text == nullptr || recorder.IsWindowActive() || recorder.NeedsGuardConfirmation()) return false;
    unsigned length = 0;
    for (;text[length];++length) {
        const auto c = static_cast<unsigned char>(text[length]);
        if (length >= 505u || c < 32u || c >= 127u) return false;
    }
    // UART maps LF to CR; the pinned Dolphin IPL logger supplies its actual source wrapper and LF.
    // SYS_Report's allocator/stdio work is reached only outside the completed/invalidated recording window.
    SYS_Report("\n%s\n",text);
    return true;
}
}
