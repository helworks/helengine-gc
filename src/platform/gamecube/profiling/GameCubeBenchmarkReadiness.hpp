#pragma once
class Core;
namespace helengine::gamecube {
/// Exact current scene, idle transition and enabled screen-camera proof. Actual submissions are checked separately.
bool IsGameCubeBenchmarkSceneReady(::Core* core);
}
