#pragma once
#include "platform/gamecube/profiling/GameCubeBenchmarkRecorder.hpp"

#if (HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE) && __has_include("helcpp_config.hpp")
#include "helcpp_config.hpp"
#endif

#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE && HELENGINE_GAMECUBE_BENCHMARK_TRACE
#error Select exactly one GameCube benchmark mode
#endif
#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
#if !defined(HE_CPP_FEATURE_RUNTIME_PROFILER) || HE_CPP_FEATURE_RUNTIME_PROFILER
#error GameCube benchmarks require the existing Common aggregate profiler OFF in both modes
#endif
#if !defined(GC_BENCH_SCENE) || !defined(GC_BENCH_SCENE_GUID) || !defined(GC_BENCH_CAPTURE_ID)
#error Explicit GameCube runtime scene and capture identity required
#endif
namespace helengine::gamecube {
#if HELENGINE_GAMECUBE_BENCHMARK_TRACE
using GameCubeActiveBenchmark = GameCubeBenchmarkRecorder<true>;
#else
using GameCubeActiveBenchmark = GameCubeBenchmarkRecorder<false>;
#endif
GameCubeActiveBenchmark& ActiveGameCubeBenchmark();
bool InitializeGameCubeBenchmark(std::uint32_t bootMemory, std::uint32_t busClock);
void ShutdownGameCubeBenchmark();
std::uint64_t GameCubeBenchmarkMicroseconds();
GameCubeBenchmarkViState::Snapshot GameCubeBenchmarkVi();
bool EmitGameCubeBenchmarkTty(void*, const char* text);
/// Restores the prior VI callback and emits an invalid terminal if a native setup/frame failure returns early.
class GameCubeBenchmarkLifetime final {
public:
    GameCubeBenchmarkLifetime(std::uint32_t bootMemory, std::uint32_t busClock);
    ~GameCubeBenchmarkLifetime();
    GameCubeBenchmarkLifetime(const GameCubeBenchmarkLifetime&) = delete;
    GameCubeBenchmarkLifetime& operator=(const GameCubeBenchmarkLifetime&) = delete;
    bool IsReady() const { return Ready; }
private:
    bool Ready;
};
}
#endif
