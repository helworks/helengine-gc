#pragma once
#include <atomic>
#include <cstdint>

namespace helengine::gamecube {
/// Converts coherent40.5MHz timebase ticks to floor microseconds without intermediate overflow.
constexpr std::uint64_t GameCubeBenchmarkTicksToMicroseconds(std::uint64_t ticks) {
    return (ticks / 81u) * 2u + ((ticks % 81u) * 2u) / 81u;
}
/// Rejects expanded or Wii bus-clock profiles rather than silently changing conversion/RAM policy.
constexpr bool GameCubeBenchmarkOriginalProfile(std::uint32_t bootMemory, std::uint32_t busClock) {
    return bootMemory == 25165824u && busClock == 162000000u;
}
/// The pilot needs the exact loaded scene and enabled screen camera; actual GX draws are checked separately.
struct GameCubeBenchmarkReadyState {
    bool ExactScene, Transition, PendingOperations;
    std::uint32_t LoadedScenes, ActiveScreenCameras;
    bool Ready() const {
        return ExactScene && !Transition && !PendingOperations && LoadedScenes == 1u && ActiveScreenCameras > 0u;
    }
};
/// The IRQ owns only these two aligned lock-free32bit fields. It performs no clock read, I/O or allocation.
class GameCubeBenchmarkViState final {
public:
    struct Snapshot { std::uint32_t Count; bool Seen; };
    void Observe(std::uint32_t count) {
        Count.store(count, std::memory_order_relaxed);
        Seen.store(1u, std::memory_order_release);
    }
    Snapshot Read() const {
        const bool observed = Seen.load(std::memory_order_acquire) != 0u;
        return {Count.load(std::memory_order_relaxed), observed};
    }
private:
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "VI IRQ state must be lock-free32bit");
    alignas(4) std::atomic<std::uint32_t> Count{0u};
    alignas(4) std::atomic<std::uint32_t> Seen{0u};
};
/// Validates coherent64bit ticks and modular32bit VI observations; no N64 software-extension IRQ bound applies.
class GameCubeBenchmarkClockGuard final {
public:
    bool Observe(std::uint64_t ticks, std::uint32_t vi, bool seen) {
        if (Failed) return false;
        if ((HaveTicks && ticks < LastTicks) || (HaveVi && (!seen || static_cast<std::uint32_t>(vi - LastVi) >= 0x80000000u))) {
            Failed = true;
            return false;
        }
        LastTicks = ticks;
        HaveTicks = true;
        if (seen) { LastVi = vi; HaveVi = true; }
        return true;
    }
private:
    std::uint64_t LastTicks = 0;
    std::uint32_t LastVi = 0;
    bool HaveTicks = false, HaveVi = false, Failed = false;
};
}
