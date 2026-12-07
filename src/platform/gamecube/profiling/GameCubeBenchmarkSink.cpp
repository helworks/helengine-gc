#include "platform/gamecube/profiling/GameCubeBenchmarkSink.hpp"
#include "platform/gamecube/profiling/GameCubeBenchmarkRuntime.hpp"
namespace helengine::gamecube {
GameCubeBenchmarkSink& ActiveGameCubeBenchmarkSink() { static GameCubeBenchmarkSink sink;return sink; }
std::uint64_t GameCubeBenchmarkSink::ReadMicroseconds() {
    const auto value=GameCubeBenchmarkMicroseconds();ActiveGameCubeBenchmark().Read(value);return value;
}
void GameCubeBenchmarkSink::RecordStage(::RuntimeCpuProfileStage stage,std::uint64_t elapsedMicroseconds) {
    ActiveGameCubeBenchmark().RecordCore(static_cast<std::uint32_t>(stage),elapsedMicroseconds);
}
void GameCubeBenchmarkSink::RecordUpdateable(::IUpdateable*,std::int32_t index,std::uint32_t typeHash,
    std::uint32_t ownerSceneEntityId,std::uint64_t elapsedMicroseconds) {
    ActiveGameCubeBenchmark().RecordComponent(index,typeHash,ownerSceneEntityId,elapsedMicroseconds);
}
void GameCubeBenchmarkSink::RegisterType(::IUpdateable*,std::uint32_t,HeCppString) { /* Explicit hash-only contract: no copied type legend. */ }
void GameCubeBenchmarkSink::ClockFault() { ActiveGameCubeBenchmark().ClockFault(); }
}
