#pragma once
#include <cstdint>
namespace helengine::gamecube {
/// Only completed indexed3D GX_End calls count; HUD/debug/2D cannot satisfy pilot readiness.
class GameCubeBenchmarkDrawCounter final {
public:
    explicit GameCubeBenchmarkDrawCounter(std::uint32_t initial=0) : Count(initial) {}
    void Reset() { Count=0; Failed=false; }
    void Submitted() { if (Count==UINT32_MAX) Failed=true; else if (!Failed) ++Count; }
    std::uint32_t Draws() const { return Failed?0:Count; }
    bool Overflowed() const { return Failed; }
private:
    std::uint32_t Count;
    bool Failed=false;
};
}
