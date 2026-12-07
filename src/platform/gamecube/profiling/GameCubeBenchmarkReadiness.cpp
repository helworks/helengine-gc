#include "Core.hpp"
#include "SceneManager.hpp"
#include "LoadedSceneRecord.hpp"
#include "ObjectManager.hpp"
#include "ICamera.hpp"
#include "Entity.hpp"
#include "platform/gamecube/profiling/GameCubeBenchmarkGuard.hpp"
#include "platform/gamecube/profiling/GameCubeBenchmarkRecorder.hpp"
namespace helengine::gamecube {
namespace {
/// Compares borrowed ASCII token bytes without constructing a temporary managed string.
bool SameSceneToken(const char* left,const char* right) {
    if (left==nullptr || right==nullptr) return false;
    for (std::uint32_t i=0;i<=80u;++i) {
        if (left[i]!=right[i]) return false;
        if (!left[i]) return true;
    }
    return false;
}
}

bool IsGameCubeBenchmarkSceneReady(::Core* core) {
    if (core==nullptr || core->get_SceneManager()==nullptr || core->get_ObjectManager()==nullptr) return false;
    auto* manager=core->get_SceneManager();auto* loaded=manager->get_LoadedScenes();
    const auto count=loaded==nullptr?0:loaded->get_Count();
    auto* scene=count==1?loaded->get_Item(0):nullptr;
    auto* cameras=core->get_ObjectManager()->get_Cameras();std::uint32_t active=0;
    if (cameras!=nullptr) for (std::int32_t i=0;i<cameras->get_Count();++i) {
        auto* camera=cameras->get_Item(i);
        if (camera!=nullptr && camera->get_Parent()!=nullptr && camera->get_Parent()->get_IsHierarchyEnabled()
            && camera->get_RenderTarget()==nullptr) ++active;
    }
    return GameCubeBenchmarkReadyState{scene!=nullptr && SameSceneToken(scene->get_SceneId().c_str(),GC_BENCH_SCENE_GUID),
        manager->get_IsSceneTransitionActive(),manager->get_HasPendingSceneOperations(),static_cast<std::uint32_t>(count),active}.Ready();
}
}
