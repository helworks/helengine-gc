#pragma once
#include "IRuntimeCpuProfileSink.hpp"
namespace helengine::gamecube {
/// Trace-only endpoint bridge; types remain hash identities and elapsed totals never become synthetic spans.
class GameCubeBenchmarkSink final : public ::IRuntimeCpuProfileSink {
public:
    std::uint64_t ReadMicroseconds() override;
    void RecordStage(::RuntimeCpuProfileStage stage,std::uint64_t elapsedMicroseconds) override;
    void RecordUpdateable(::IUpdateable* item,std::int32_t index,std::uint32_t typeHash,
        std::uint32_t ownerSceneEntityId,std::uint64_t elapsedMicroseconds) override;
    void RegisterType(::IUpdateable* item,std::uint32_t typeHash,HeCppString typeName) override;
    void ClockFault() override;
};
GameCubeBenchmarkSink& ActiveGameCubeBenchmarkSink();
}
