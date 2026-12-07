#include "SpriteQuad2D.hpp"
#include "platform/gamecube/GameCubeRasterRenderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <ogc/system.h>

#include "byte4.hpp"
#include "CameraClearSettings.hpp"
#include "CameraComponent.hpp"
#include "ClipRectComponent.hpp"
#include "Component.hpp"
#include "Entity.hpp"
#include "IDrawable3D.hpp"
#include "IRoundedRectDrawable2D.hpp"
#include "ISpriteDrawable2D.hpp"
#include "ITextDrawable2D.hpp"
#include "FontAsset.hpp"
#include "FontChar.hpp"
#include "FontInfo.hpp"
#include "LightComponent.hpp"
#include "LightType.hpp"
#include "MaterialRenderState.hpp"
#include "RenderFrameDrawableSubmission.hpp"
#include "RenderFrameLightSubmission.hpp"
#include "RenderCommandList2D.hpp"
#include "RenderCommand2DType.hpp"
#include "runtime/native_cast.hpp"
#include "RuntimeMaterial.hpp"
#include "RuntimeMaterialLightingModel.hpp"
#include "RuntimeTexture.hpp"
#include "RuntimeSubmesh.hpp"
#include "float2.hpp"
#include "float3.hpp"
#include "float4.hpp"
#include "float4x4.hpp"
#include "TextLayoutAlignmentUtils.hpp"
#include "TextLayoutUtils.hpp"
#include "int2.hpp"
#include "platform/gamecube/GameCubeFramePlan.hpp"
#include "platform/gamecube/GameCubeApplication.hpp"
#include "platform/gamecube/GameCubeMeshCache.hpp"
#include "platform/gamecube/GameCubeRenderManager2D.hpp"
#include "platform/gamecube/GameCubeRuntimeMaterial.hpp"
#include "platform/gamecube/GameCubeRuntimeModel.hpp"
#include "platform/gamecube/GameCubeRuntimeTexture.hpp"
#include "runtime/native_exceptions.hpp"
#include "runtime/native_list.hpp"

namespace {
    constexpr u8 OpaqueMeshColorRed = 255;
    constexpr u8 OpaqueMeshColorGreen = 255;
    constexpr u8 OpaqueMeshColorBlue = 255;
    constexpr u8 OpaqueMeshColorAlpha = 255;

#if HELENGINE_GAMECUBE_LOGO_ANIMATION_DIAGNOSTIC
    /// Samples a rotating 2D sprite and latches a code when its submitted rotation is discontinuous before GX presentation.
    /// <param name="rotation">Submitted clockwise sprite rotation in radians.</param>
    void ReportLogoAnimationDiscontinuity(float rotation) {
        constexpr float stationaryDeltaThreshold = 0.001f;
        constexpr float largeDeltaThreshold = 0.10f;
        constexpr uint32_t rapidDirectionChangeWindow = 8U;
        constexpr uint32_t rapidDirectionChangeLimit = 3U;
        constexpr float fullRotation = 6.28318530717958647692f;
        constexpr float halfRotation = fullRotation * 0.5f;

        if (std::fabs(rotation) < stationaryDeltaThreshold) {
            return;
        }

        static bool hasPreviousRotation = false;
        static float previousRotation = 0.0f;
        static int32_t previousDirection = 0;
        static uint32_t sampleCount = 0U;
        static uint32_t lastDirectionChangeSample = 0U;
        static uint32_t rapidDirectionChangeCount = 0U;

        sampleCount++;
        if (!hasPreviousRotation) {
            helengine::gamecube::LatchLogoAnimationDiagnosticCode(0xA000U);
            previousRotation = rotation;
            hasPreviousRotation = true;
            return;
        }

        float delta = rotation - previousRotation;
        previousRotation = rotation;
        while (delta > halfRotation) {
            delta -= fullRotation;
        }
        while (delta < -halfRotation) {
            delta += fullRotation;
        }

        if (std::fabs(delta) < stationaryDeltaThreshold) {
            return;
        }
        if (std::fabs(delta) > largeDeltaThreshold) {
            helengine::gamecube::LatchLogoAnimationDiagnosticCode(0xA101U);
            return;
        }

        const int32_t direction = delta > 0.0f ? 1 : -1;
        if (previousDirection != 0 && direction != previousDirection) {
            if (sampleCount - lastDirectionChangeSample <= rapidDirectionChangeWindow) {
                rapidDirectionChangeCount++;
            } else {
                rapidDirectionChangeCount = 1U;
            }
            lastDirectionChangeSample = sampleCount;
            if (rapidDirectionChangeCount >= rapidDirectionChangeLimit) {
                helengine::gamecube::LatchLogoAnimationDiagnosticCode(0xA102U);
            }
        }
        previousDirection = direction;
    }
#endif
}

#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
#undef SYS_Report
#define SYS_Report(...) ((void)0)
#endif

namespace helengine::gamecube {
    /// Creates the raster renderer with a shared runtime-model cache.
    GameCubeRasterRenderer::GameCubeRasterRenderer(GameCubeMeshCache* meshCache)
        : MeshCache(meshCache)
        , HasLoggedFirstTexturedDraw(false)
        , HasLoggedFirstLightingState(false)
        , HasLoggedFirstLitDraw(false)
        , HasSubmittedOverlayGxProbe(false)
        , HasLoggedOverlayRectangle(false)
        , HasLoggedOverlayQueueSummary(false)
        , ReportedCameraPlanClasses(0U)
        , CachedTextLayouts()
        , TextLineOffsetsScratch()
        , TextLineScratch()
        , RoundedRectOutlineScratch()
        , ActiveTextLayoutFrameId(0U) {
        if (MeshCache == nullptr) {
            throw new ArgumentNullException("meshCache");
        }

        CachedTextLayouts.reserve(32U);
        TextLineOffsetsScratch.reserve(8U);
        TextLineScratch.reserve(128U);
        RoundedRectOutlineScratch.reserve(40U);
    }

    /// Draws one extracted camera frame through GX and reports whether this frame claimed scene presentation ownership.
    bool GameCubeRasterRenderer::DrawFrame(GameCubeFramePlan* framePlan) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        CameraClearSettings clearSettings = framePlan->Camera->get_ClearSettings();
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        const uint8_t cameraDrawOrder = framePlan->Camera->get_CameraDrawOrder();
        const uint8_t cameraPlanClass = cameraDrawOrder == 0U
            ? 0x01U
            : cameraDrawOrder == 0xFFU
                ? 0x02U
                : 0x04U;
        if ((ReportedCameraPlanClasses & cameraPlanClass) == 0U) {
            SYS_Report(
                "[GC] Camera plan order=%u logical=(%.1f,%.1f,%.1f,%.1f) physical=(%.1f,%.1f,%.1f,%.1f) clearColor=%d clearDepth=%d\n",
                static_cast<unsigned int>(cameraDrawOrder),
                static_cast<double>(framePlan->LogicalViewport.X),
                static_cast<double>(framePlan->LogicalViewport.Y),
                static_cast<double>(framePlan->LogicalViewport.Z),
                static_cast<double>(framePlan->LogicalViewport.W),
                static_cast<double>(framePlan->PhysicalViewport.X),
                static_cast<double>(framePlan->PhysicalViewport.Y),
                static_cast<double>(framePlan->PhysicalViewport.Z),
                static_cast<double>(framePlan->PhysicalViewport.W),
                clearSettings.get_ClearColorEnabled() ? 1 : 0,
                clearSettings.get_ClearDepthEnabled() ? 1 : 0);
            ReportedCameraPlanClasses |= cameraPlanClass;
        }
#endif

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD100U);
#endif
        GX_SetCopyClear(ResolveClearColor(clearSettings), ResolveClearDepth(clearSettings));
        GX_SetViewport(static_cast<float>(framePlan->PhysicalViewport.X), static_cast<float>(framePlan->PhysicalViewport.Y), static_cast<float>(framePlan->PhysicalViewport.Z), static_cast<float>(framePlan->PhysicalViewport.W), 0.0f, 1.0f);
        GX_SetScissor(
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
        GX_InvVtxCache();
        GX_InvalidateTexAll();

        Mtx44 projectionMatrix;
        CopyProjectionMatrixToGx(framePlan->Projection, projectionMatrix);
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD101U);
#endif
        GX_LoadProjectionMtx(projectionMatrix, GX_PERSPECTIVE);

        if (framePlan->DrawableSubmissions->get_Count() <= 0) {
            return true;
        }

        for (int32_t submissionIndex = 0; submissionIndex < framePlan->DrawableSubmissions->get_Count(); submissionIndex++) {
            RenderFrameDrawableSubmission* submission = framePlan->DrawableSubmissions->get_Item(submissionIndex);
            if (submission == nullptr || submission->get_Drawable() == nullptr) {
                continue;
            }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD102U);
#endif
            GameCubeRuntimeModel* runtimeModel = MeshCache->Resolve(submission->get_Drawable()->get_Model());
            if (runtimeModel == nullptr) {
                throw new InvalidOperationException("GameCube mesh cache must resolve runtime models for extracted drawable submissions.");
            }

            Array<RuntimeSubmesh*>* submeshes = runtimeModel->get_Submeshes();
            if (submeshes == nullptr || submeshes == Array<RuntimeSubmesh*>::Empty()) {
                throw new InvalidOperationException("GameCube runtime models must provide runtime submesh metadata.");
            }

            const int32_t submeshIndex = submission->get_SubmeshIndex();
            if (submeshIndex < 0 || submeshIndex >= submeshes->get_Length()) {
                throw new InvalidOperationException("GameCube drawable submission submesh index is outside the runtime model submesh range.");
            }

            Entity* entity = submission->get_Drawable()->get_Parent();
            if (entity == nullptr) {
                throw new InvalidOperationException("GameCube drawable submissions require a parent entity.");
            }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD103U);
#endif
            DrawSubmesh(framePlan, submission, runtimeModel, (*submeshes)[submeshIndex], entity);
        }

        return true;
    }

    /// Establishes the viewport and scissor for a camera whose frame contains only 2D content.
    void GameCubeRasterRenderer::PrepareOverlayViewport(GameCubeFramePlan* framePlan) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        GX_SetViewport(static_cast<float>(framePlan->PhysicalViewport.X), static_cast<float>(framePlan->PhysicalViewport.Y), static_cast<float>(framePlan->PhysicalViewport.Z), static_cast<float>(framePlan->PhysicalViewport.W), 0.0f, 1.0f);
        GX_SetScissor(
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
    }

    /// Starts the shared overlay frame so text-layout cache state remains valid across every camera plan.
    void GameCubeRasterRenderer::BeginOverlayFrame() {
        ActiveTextLayoutFrameId++;
    }

    /// Completes the shared overlay frame and discards text-layout cache entries not used by any camera plan.
    void GameCubeRasterRenderer::EndOverlayFrame() {
        PruneTextLayoutCache();
    }

    /// Draws the captured 2D overlay drawables for one camera through GX.
    void GameCubeRasterRenderer::Render2D(GameCubeFramePlan* framePlan, const GameCubeRenderManager2D& renderManager2D) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD610U);
#endif
        Configure2DProjection(framePlan);
        if (framePlan->DrawableSubmissions->get_Count() <= 0) {
            CameraClearSettings clearSettings = framePlan->Camera->get_ClearSettings();
            if (clearSettings.get_ClearColorEnabled()) {
                Configure2DPipeline(false);
                float x = 0.0f;
                float y = 0.0f;
                float width = static_cast<float>(framePlan->LogicalViewport.Z);
                float height = static_cast<float>(framePlan->LogicalViewport.W);
                TransformLogicalRectToPhysicalViewport(framePlan, x, y, width, height);
                DrawSolidQuad2D(x, y, width, height, ResolveClearColor(clearSettings));
            }
        }
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD611U);
        if (!HasSubmittedOverlayGxProbe && framePlan->Camera->get_CameraDrawOrder() == 0U) {
            Configure2DPipeline(false);
            DrawSolidQuad2D(0.0f, 0.0f, 64.0f, 64.0f, GXColor { 0xFF, 0x00, 0x00, 0xFF });
            GXColor probeColor {};
            GX_DrawDone();
            GX_PeekARGB(24U, 24U, &probeColor);
            SYS_Report(
                "[GC] Overlay GX probe cameraOrder=%u logical=(%.1f,%.1f,%.1f,%.1f) physical=(%.1f,%.1f,%.1f,%.1f)\n",
                static_cast<unsigned int>(framePlan->Camera->get_CameraDrawOrder()),
                static_cast<double>(framePlan->LogicalViewport.X),
                static_cast<double>(framePlan->LogicalViewport.Y),
                static_cast<double>(framePlan->LogicalViewport.Z),
                static_cast<double>(framePlan->LogicalViewport.W),
                static_cast<double>(framePlan->PhysicalViewport.X),
                static_cast<double>(framePlan->PhysicalViewport.Y),
                static_cast<double>(framePlan->PhysicalViewport.Z),
                static_cast<double>(framePlan->PhysicalViewport.W));
            SYS_Report(
                "[GC] Overlay EFB after probe topLeft=(%02X,%02X,%02X,%02X)\n",
                probeColor.r,
                probeColor.g,
                probeColor.b,
                probeColor.a);
            HasSubmittedOverlayGxProbe = true;
        }
#endif
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD612U);
#endif

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD620U);
#endif
        const std::vector<GameCubeRoundedRectDrawCommand>& roundedRectQueue = renderManager2D.GetRoundedRectQueue();
        const std::vector<GameCubeSpriteDrawCommand>& spriteQueue = renderManager2D.GetSpriteQueue();
        const std::vector<GameCubeTextDrawCommand>& textQueue = renderManager2D.GetTextQueue();
        std::size_t roundedRectCount = 0U;
        std::size_t spriteCount = 0U;
        std::size_t textCount = 0U;
        for (const GameCubeDrawCommand2D& command : renderManager2D.GetDrawQueue()) {
            if (command.Camera != framePlan->Camera) {
                continue;
            }

            if (command.Type == GameCubeDrawCommandType2D::RoundedRect) {
                if (command.TypeQueueIndex >= roundedRectQueue.size()) {
                    throw new InvalidOperationException("GameCube ordered 2D draw queue referenced a missing rounded-rectangle command.");
                }

                roundedRectCount++;
                RenderRoundedRect2D(framePlan, roundedRectQueue[command.TypeQueueIndex]);
            } else if (command.Type == GameCubeDrawCommandType2D::Sprite) {
                if (command.TypeQueueIndex >= spriteQueue.size()) {
                    throw new InvalidOperationException("GameCube ordered 2D draw queue referenced a missing sprite command.");
                }

                spriteCount++;
                RenderSprite2D(framePlan, spriteQueue[command.TypeQueueIndex]);
            } else if (command.Type == GameCubeDrawCommandType2D::Text) {
                if (command.TypeQueueIndex >= textQueue.size()) {
                    throw new InvalidOperationException("GameCube ordered 2D draw queue referenced a missing text command.");
                }

                textCount++;
                RenderText2D(framePlan, textQueue[command.TypeQueueIndex]);
            } else {
                throw new InvalidOperationException("GameCube ordered 2D draw queue contained an unsupported command type.");
            }
        }
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD621U);
#endif
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD641U);
        if (!HasLoggedOverlayQueueSummary && framePlan->Camera->get_CameraDrawOrder() == 0U) {
            GXColor probeColor {};
            GX_DrawDone();
            GX_PeekARGB(24U, 24U, &probeColor);
            SYS_Report(
                "[GC] Overlay queue summary cameraOrder=0 rectangles=%lu sprites=%lu text=%lu\n",
                static_cast<unsigned long>(roundedRectCount),
                static_cast<unsigned long>(spriteCount),
                static_cast<unsigned long>(textCount));
            SYS_Report(
                "[GC] Overlay EFB after camera order=0 topLeft=(%02X,%02X,%02X,%02X)\n",
                probeColor.r,
                probeColor.g,
                probeColor.b,
                probeColor.a);
            HasLoggedOverlayQueueSummary = true;
        }
#endif
        GX_SetScissor(
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
            static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD650U);
#endif
    }

    /// Configures the GX state used by the current opaque mesh path.
    void GameCubeRasterRenderer::ConfigurePipeline(bool useTexturedBranch, bool useIndexedGeometry) {
        GX_ClearVtxDesc();
        GX_SetVtxDesc(GX_VA_POS, useIndexedGeometry ? GX_INDEX16 : GX_DIRECT);
        GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
        GX_SetVtxDesc(GX_VA_TEX0, useTexturedBranch ? GX_DIRECT : GX_NONE);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
        GX_SetNumChans(1);
        GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
        GX_SetNumTexGens(useTexturedBranch ? 1 : 0);
        if (useTexturedBranch) {
            GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        }
        GX_SetNumTevStages(1);
        GX_SetTevOrder(GX_TEVSTAGE0, useTexturedBranch ? GX_TEXCOORD0 : GX_TEXCOORDNULL, useTexturedBranch ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, useTexturedBranch ? GX_MODULATE : GX_PASSCLR);
        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetZCompLoc(GX_TRUE);
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(GX_FALSE);
    }

    /// Configures the GX state used by the indexed lit mesh path with GX fixed-function lighting enabled.
    void GameCubeRasterRenderer::ConfigureLitPipeline(bool useTexturedBranch, bool useIndexedGeometry) {
        GX_ClearVtxDesc();
        GX_SetVtxDesc(GX_VA_POS, useIndexedGeometry ? GX_INDEX16 : GX_DIRECT);
        GX_SetVtxDesc(GX_VA_NRM, useIndexedGeometry ? GX_INDEX16 : GX_DIRECT);
        GX_SetVtxDesc(GX_VA_CLR0, GX_NONE);
        GX_SetVtxDesc(GX_VA_TEX0, useTexturedBranch ? GX_DIRECT : GX_NONE);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
        GX_SetNumChans(1);
        GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
        GX_SetNumTexGens(useTexturedBranch ? 1 : 0);
        if (useTexturedBranch) {
            GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        }
        GX_SetNumTevStages(1);
        GX_SetTevOrder(GX_TEVSTAGE0, useTexturedBranch ? GX_TEXCOORD0 : GX_TEXCOORDNULL, useTexturedBranch ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, useTexturedBranch ? GX_MODULATE : GX_PASSCLR);
        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetZCompLoc(GX_TRUE);
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(GX_FALSE);
    }

    /// Binds the cached mesh arrays used by the indexed GameCube draw path.
    void GameCubeRasterRenderer::BindCachedMeshArrays(GameCubeCachedMeshData* cachedMeshData, bool useTexturedBranch) {
        if (cachedMeshData == nullptr) {
            throw new ArgumentNullException("cachedMeshData");
        } else if (cachedMeshData->PackedPositions == nullptr || cachedMeshData->PackedPositions == Array<GameCubePackedPosition3>::Empty() || cachedMeshData->PackedPositions->Length == 0) {
            throw new InvalidOperationException("GameCube cached mesh arrays must contain cached positions.");
        }

        GX_SetArray(GX_VA_POS, &(*cachedMeshData->PackedPositions)[0], sizeof(GameCubePackedPosition3));
        if (cachedMeshData->HasNormals) {
            if (cachedMeshData->PackedNormals == nullptr || cachedMeshData->PackedNormals == Array<GameCubePackedNormal3>::Empty() || cachedMeshData->PackedNormals->Length == 0) {
                throw new InvalidOperationException("GameCube lit cached mesh arrays require packed normals.");
            }

            GX_SetArray(GX_VA_NRM, &(*cachedMeshData->PackedNormals)[0], sizeof(GameCubePackedNormal3));
        }

        if (useTexturedBranch) {
            if (!cachedMeshData->HasTexCoords || cachedMeshData->PackedTexCoords == nullptr || cachedMeshData->PackedTexCoords == Array<GameCubePackedTexCoord2>::Empty() || cachedMeshData->PackedTexCoords->Length == 0) {
                throw new InvalidOperationException("GameCube textured cached mesh arrays require cached texture coordinates.");
            }

            GX_SetArray(GX_VA_TEX0, &(*cachedMeshData->PackedTexCoords)[0], sizeof(GameCubePackedTexCoord2));
        }
    }

    /// Configures one GX directional-light state block from the extracted render-frame lighting inputs.
    void GameCubeRasterRenderer::ConfigureDirectionalLight(GameCubeFramePlan* framePlan, GXLightObj& lightObject, GXColor& ambientColor, bool& hasDirectionalLight) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        float3 ambientRgb(0.0f, 0.0f, 0.0f);
        float3 directionalRgb(0.0f, 0.0f, 0.0f);
        float3 directionalDirection(0.0f, 0.0f, -1.0f);
        float3 directionalPosition(0.0f, 0.0f, 1024.0f);
        hasDirectionalLight = false;

        for (int32_t lightIndex = 0; lightIndex < framePlan->LightSubmissions->get_Count(); lightIndex++) {
            RenderFrameLightSubmission* submission = framePlan->LightSubmissions->get_Item(lightIndex);
            if (submission == nullptr) {
                continue;
            }

            LightComponent* light = submission->get_Light();
            if (light == nullptr) {
                continue;
            }

            float4 lightColor = light->get_Color();
            float3 rgb = float3(lightColor.X, lightColor.Y, lightColor.Z) * light->get_Intensity();
            if (submission->get_LightType() == LightType::Ambient) {
                ambientRgb = ambientRgb + rgb;
                continue;
            } else if (submission->get_LightType() != LightType::Directional || hasDirectionalLight) {
                continue;
            }

            Entity* lightEntity = light->get_Parent();
            if (lightEntity == nullptr) {
                continue;
            }

            float4 lightOrientation = lightEntity->get_Orientation();
            lightOrientation.Normalize();
            // GX diffuse lighting expects a positional source, so emulate a directional light with a far non-attenuated view-space light position.
            directionalDirection = float4::RotateVector(float3(0.0f, 0.0f, -1.0f), lightOrientation);
            directionalDirection = TransformDirectionToViewSpace(float3::Normalize(directionalDirection), framePlan->View);
            directionalPosition = float3::Normalize(directionalDirection) * -1024.0f;
            directionalRgb = rgb;
            hasDirectionalLight = true;
        }

        ambientColor = ConvertLightingColorToGx(ambientRgb);
        GX_SetChanAmbColor(GX_COLOR0A0, ambientColor);

        if (!HasLoggedFirstLightingState) {
            HasLoggedFirstLightingState = true;
            SYS_Report(
                "[GC] Lighting state: frameLights=%ld ambientRgb=(%.3f, %.3f, %.3f) ambientGx=(%u, %u, %u) hasDirectional=%d directionalRgb=(%.3f, %.3f, %.3f) directionalView=(%.3f, %.3f, %.3f) directionalPos=(%.3f, %.3f, %.3f)\n",
                static_cast<long>(framePlan->LightSubmissions->get_Count()),
                static_cast<double>(ambientRgb.X),
                static_cast<double>(ambientRgb.Y),
                static_cast<double>(ambientRgb.Z),
                static_cast<unsigned int>(ambientColor.r),
                static_cast<unsigned int>(ambientColor.g),
                static_cast<unsigned int>(ambientColor.b),
                hasDirectionalLight ? 1 : 0,
                static_cast<double>(directionalRgb.X),
                static_cast<double>(directionalRgb.Y),
                static_cast<double>(directionalRgb.Z),
                static_cast<double>(directionalDirection.X),
                static_cast<double>(directionalDirection.Y),
                static_cast<double>(directionalDirection.Z),
                static_cast<double>(directionalPosition.X),
                static_cast<double>(directionalPosition.Y),
                static_cast<double>(directionalPosition.Z));
        }

        if (!hasDirectionalLight) {
            GX_InitLightPos(&lightObject, 0.0f, 0.0f, 1024.0f);
            GX_InitLightColor(&lightObject, GXColor { 0x00, 0x00, 0x00, 0xFF });
            GX_LoadLightObj(&lightObject, GX_LIGHT0);
            return;
        }

        GX_InitLightPos(&lightObject, static_cast<float>(directionalPosition.X), static_cast<float>(directionalPosition.Y), static_cast<float>(directionalPosition.Z));
        GX_InitLightColor(&lightObject, ConvertLightingColorToGx(directionalRgb));
        GX_LoadLightObj(&lightObject, GX_LIGHT0);
    }

    /// Draws the engine indicator directly in physical pixels, without a camera or inherited scissor.
    void GameCubeRasterRenderer::RenderDebugBuildIndicator(GameCubeRenderManager2D& renderManager2D, uint16_t width, uint16_t height) {
        RenderCommandList2D* commands = renderManager2D.BuildDebugBuildIndicatorCommands(width, height);
        if (commands == nullptr || commands->get_Count() == 0) return;
        GX_SetViewport(0.0f, 0.0f, width, height, 0.0f, 1.0f);
        GX_SetScissor(0, 0, width, height);
        Mtx44 projection;
        guOrtho(projection, 0.0f, height, 0.0f, width, -1.0f, 1.0f);
        GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
        Mtx identity = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};
        GX_LoadPosMtxImm(identity, GX_PNMTX0);
        GX_SetCurrentMtx(GX_PNMTX0);
        for (int32_t index = 0; index < commands->get_Count(); ++index) {
            if (commands->GetCommandType(index) == RenderCommand2DType::RoundedRect) {
                const int32_t payload = commands->GetRoundedRectPayloadIndex(index);
                const float4 bounds = commands->GetRoundedRectBounds(payload);
                const byte4 color = commands->GetRoundedRectFillColor(payload);
                Configure2DPipeline(false);
                DrawSolidQuad2D(static_cast<float>(bounds.X), static_cast<float>(bounds.Y),
                    static_cast<float>(bounds.Z), static_cast<float>(bounds.W), GXColor{color.X, color.Y, color.Z, color.W});
            } else if (commands->GetCommandType(index) == RenderCommand2DType::GlyphQuad) {
                const int32_t payload = commands->GetGlyphQuadPayloadIndex(index);
                auto* texture = he_cpp_try_cast<GameCubeRuntimeTexture>(commands->GetGlyphQuadTexture(payload));
                if (texture == nullptr) throw new InvalidOperationException("GameCube indicator requires a native font atlas.");
                const float4 bounds = commands->GetGlyphQuadBounds(payload);
                const byte4 color = commands->GetGlyphQuadColor(payload);
                Configure2DPipeline(true);
                DrawTexturedQuad2D(static_cast<float>(bounds.X), static_cast<float>(bounds.Y),
                    static_cast<float>(bounds.Z), static_cast<float>(bounds.W), commands->GetGlyphQuadSourceRect(payload),
                    GXColor{color.X, color.Y, color.Z, color.W}, texture);
            }
        }
    }

    /// Configures the GX state used by the current 2D overlay path.
    void GameCubeRasterRenderer::Configure2DPipeline(bool useTexturedBranch) {
        GX_ClearVtxDesc();
        GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
        GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
        GX_SetVtxDesc(GX_VA_TEX0, useTexturedBranch ? GX_DIRECT : GX_NONE);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
        GX_SetNumChans(1);
        GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
        GX_SetNumTexGens(useTexturedBranch ? 1 : 0);
        if (useTexturedBranch) {
            GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        }
        GX_SetNumTevStages(1);
        GX_SetTevOrder(GX_TEVSTAGE0, useTexturedBranch ? GX_TEXCOORD0 : GX_TEXCOORDNULL, useTexturedBranch ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, useTexturedBranch ? GX_MODULATE : GX_PASSCLR);
        GX_SetCullMode(GX_CULL_NONE);
        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        GX_SetZCompLoc(GX_TRUE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(GX_TRUE);
    }

    /// Converts the authored runtime clear settings into the presented GX clear color.
    GXColor GameCubeRasterRenderer::ResolveClearColor(CameraClearSettings clearSettings) {
        if (!clearSettings.get_ClearColorEnabled()) {
            return GXColor { 0x64, 0x95, 0xED, 0xFF };
        }

        float4 color = clearSettings.get_ClearColor();
        return GXColor {
            static_cast<u8>(static_cast<int32_t>(color.X * 255.0f)),
            static_cast<u8>(static_cast<int32_t>(color.Y * 255.0f)),
            static_cast<u8>(static_cast<int32_t>(color.Z * 255.0f)),
            static_cast<u8>(static_cast<int32_t>(color.W * 255.0f))
        };
    }

    /// Converts the authored runtime clear depth into GX packed depth.
    uint32_t GameCubeRasterRenderer::ResolveClearDepth(CameraClearSettings clearSettings) {
        if (!clearSettings.get_ClearDepthEnabled()) {
            return 0x00FFFFFF;
        }

        return static_cast<uint32_t>(clearSettings.get_ClearDepth() * 16777215.0f);
    }

    /// Loads the viewport-relative orthographic projection without replacing the camera viewport or scissor established by its frame pass.
    void GameCubeRasterRenderer::Configure2DProjection(GameCubeFramePlan* framePlan) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        Mtx44 projectionMatrix;
        guOrtho(
            projectionMatrix,
            0.0f,
            static_cast<float>(framePlan->PhysicalViewport.W),
            0.0f,
            static_cast<float>(framePlan->PhysicalViewport.Z),
            -1.0f,
            1.0f);
        GX_LoadProjectionMtx(projectionMatrix, GX_ORTHOGRAPHIC);

        Mtx identityMatrix = {
            { 1.0f, 0.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f, 0.0f }
        };
        GX_LoadPosMtxImm(identityMatrix, GX_PNMTX0);
        GX_SetCurrentMtx(GX_PNMTX0);
    }

    /// Copies one generated affine matrix directly into a GX position matrix without runtime reinterpretation.
    void GameCubeRasterRenderer::CopyAffineMatrixToGx(const float4x4& source, Mtx& destination) {
        destination[0][0] = static_cast<float>(source.M11);
        destination[0][1] = static_cast<float>(source.M21);
        destination[0][2] = static_cast<float>(source.M31);
        destination[0][3] = static_cast<float>(source.M41);
        destination[1][0] = static_cast<float>(source.M12);
        destination[1][1] = static_cast<float>(source.M22);
        destination[1][2] = static_cast<float>(source.M32);
        destination[1][3] = static_cast<float>(source.M42);
        destination[2][0] = static_cast<float>(source.M13);
        destination[2][1] = static_cast<float>(source.M23);
        destination[2][2] = static_cast<float>(source.M33);
        destination[2][3] = static_cast<float>(source.M43);
    }

    /// Copies one generated projection matrix into the GX projection upload layout.
    void GameCubeRasterRenderer::CopyProjectionMatrixToGx(const float4x4& source, Mtx44& destination) {
        destination[0][0] = static_cast<float>(source.M11);
        destination[0][1] = static_cast<float>(source.M21);
        destination[0][2] = static_cast<float>(source.M31);
        destination[0][3] = static_cast<float>(source.M41);
        destination[1][0] = static_cast<float>(source.M12);
        destination[1][1] = static_cast<float>(source.M22);
        destination[1][2] = static_cast<float>(source.M32);
        destination[1][3] = static_cast<float>(source.M42);
        destination[2][0] = static_cast<float>(source.M13);
        destination[2][1] = static_cast<float>(source.M23);
        destination[2][2] = static_cast<float>(source.M33 + 1.0f);
        destination[2][3] = static_cast<float>(source.M43);
        destination[3][0] = static_cast<float>(source.M14);
        destination[3][1] = static_cast<float>(source.M24);
        destination[3][2] = static_cast<float>(source.M34);
        destination[3][3] = static_cast<float>(source.M44);
    }

    /// Maps one logical 2D rectangle from shared-engine viewport space into the active physical GameCube viewport.
    void GameCubeRasterRenderer::TransformLogicalRectToPhysicalViewport(GameCubeFramePlan* framePlan, float& x, float& y, float& width, float& height) const {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (framePlan->LogicalViewport.Z <= 0.0f) {
            throw new InvalidOperationException("GameCube logical viewport width must be positive before mapping 2D rectangles.");
        } else if (framePlan->LogicalViewport.W <= 0.0f) {
            throw new InvalidOperationException("GameCube logical viewport height must be positive before mapping 2D rectangles.");
        }

        const float horizontalScale = static_cast<float>(framePlan->PhysicalViewport.Z / framePlan->LogicalViewport.Z);
        const float verticalScale = static_cast<float>(framePlan->PhysicalViewport.W / framePlan->LogicalViewport.W);
        x *= horizontalScale;
        y *= verticalScale;
        width *= horizontalScale;
        height *= verticalScale;
    }

    /// Maps a generated sprite point in configured arithmetic without binding engine storage to native f32 references.
    void GameCubeRasterRenderer::TransformLogicalPointToPhysicalViewport(GameCubeFramePlan* framePlan, float2& point) const {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (framePlan->LogicalViewport.Z <= 0.0f || framePlan->LogicalViewport.W <= 0.0f) {
            throw new InvalidOperationException("GameCube logical viewport dimensions must be positive before mapping sprite points.");
        }
        const RealEvaluation horizontalScale = framePlan->PhysicalViewport.Z / framePlan->LogicalViewport.Z;
        const RealEvaluation verticalScale = framePlan->PhysicalViewport.W / framePlan->LogicalViewport.W;
        point.X *= horizontalScale;
        point.Y *= verticalScale;
    }

    /// Loads one GX normal matrix derived from the current authored model-view transform so fixed-function lighting stays in view space.
    void GameCubeRasterRenderer::LoadNormalMatrix(const Mtx& modelViewMatrix) {
        Mtx sourceModelViewMatrix;
        std::memcpy(sourceModelViewMatrix, modelViewMatrix, sizeof(Mtx));
        Mtx inverseModelViewMatrix;
        if (guMtxInverse(sourceModelViewMatrix, inverseModelViewMatrix) == 0U) {
            throw new InvalidOperationException("GameCube lit rendering requires an invertible model-view matrix.");
        }

        Mtx normalMatrix;
        guMtxTranspose(inverseModelViewMatrix, normalMatrix);
        GX_LoadNrmMtxImm(normalMatrix, GX_PNMTX0);
    }

    /// Resolves whether one submission should use the lit branch for the current checkpoint.
    bool GameCubeRasterRenderer::UsesLitBranch(RenderFrameDrawableSubmission* submission) {
        if (submission == nullptr) {
            throw new ArgumentNullException("submission");
        }

        RuntimeMaterial* material = submission->get_Material();
        if (material == nullptr) {
            throw new InvalidOperationException("GameCube drawable submission requires a runtime material.");
        }

        if (material->get_LightingModel() == RuntimeMaterialLightingModel::Unlit) {
            return false;
        }

        return material->get_LightingModel() == RuntimeMaterialLightingModel::MetalRoughPbr;
    }

    /// Resolves one GameCube-native runtime texture from the current material graph when present.
    GameCubeRuntimeTexture* GameCubeRasterRenderer::ResolveBoundTexture(GameCubeRuntimeMaterial* material) {
        if (material == nullptr) {
            throw new ArgumentNullException("material");
        }

        RuntimeTexture* runtimeTexture = material->GetOwnedDiffuseTexture();
        if (runtimeTexture == nullptr) {
            return nullptr;
        }

        GameCubeRuntimeTexture* gameCubeRuntimeTexture = static_cast<GameCubeRuntimeTexture*>(runtimeTexture);
        if (gameCubeRuntimeTexture == nullptr || !gameCubeRuntimeTexture->HasNativeTextureObject()) {
            return nullptr;
        }

        return gameCubeRuntimeTexture;
    }

    /// Maps the shared material cull-mode contract onto GX's reversed face-culling convention so closed meshes keep their outward-facing triangles.
    u8 GameCubeRasterRenderer::ResolveGxCullMode(MaterialCullMode cullMode) {
        switch (cullMode) {
            case MaterialCullMode::None:
                return GX_CULL_NONE;

            case MaterialCullMode::Back:
                return GX_CULL_FRONT;

            case MaterialCullMode::Front:
                return GX_CULL_BACK;
        }

        throw new InvalidOperationException("Unsupported material cull mode for GameCube GX submission.");
    }

    /// Converts a normalized RGB lighting value into a GX color with full alpha.
    GXColor GameCubeRasterRenderer::ConvertLightingColorToGx(float3 color) {
        return GXColor {
            static_cast<u8>(static_cast<int32_t>(RealMath::Clamp(color.X, RealEvaluation(0), RealEvaluation(1)) * 255.0f)),
            static_cast<u8>(static_cast<int32_t>(RealMath::Clamp(color.Y, RealEvaluation(0), RealEvaluation(1)) * 255.0f)),
            static_cast<u8>(static_cast<int32_t>(RealMath::Clamp(color.Z, RealEvaluation(0), RealEvaluation(1)) * 255.0f)),
            0xFF
        };
    }

    /// Converts one shared-engine byte color into a GX color.
    GXColor GameCubeRasterRenderer::ConvertByteColorToGx(const byte4& color) {
        return GXColor {
            color.X,
            color.Y,
            color.Z,
            color.W
        };
    }

    /// Transforms one world-space direction through the frame-plan view rotation so GX lighting receives a view-space light direction.
    float3 GameCubeRasterRenderer::TransformDirectionToViewSpace(const float3& direction, const float4x4& viewMatrix) {
        float3 transformedDirection;
        transformedDirection.X = (direction.X * viewMatrix.M11) + (direction.Y * viewMatrix.M21) + (direction.Z * viewMatrix.M31);
        transformedDirection.Y = (direction.X * viewMatrix.M12) + (direction.Y * viewMatrix.M22) + (direction.Z * viewMatrix.M32);
        transformedDirection.Z = (direction.X * viewMatrix.M13) + (direction.Y * viewMatrix.M23) + (direction.Z * viewMatrix.M33);
        return float3::Normalize(transformedDirection);
    }

    /// Builds one authored world matrix through the generated platform-adapted float4x4 runtime.
    void GameCubeRasterRenderer::BuildWorldMatrix(Entity* entity, float4x4& worldMatrix) {
        if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        }

        float3 entityScale = entity->get_Scale();
        float4 entityOrientation = entity->get_Orientation();
        float3 entityPosition = entity->get_Position();
        entityOrientation.Normalize();
        const RealEvaluation xx = entityOrientation.X * entityOrientation.X;
        const RealEvaluation yy = entityOrientation.Y * entityOrientation.Y;
        const RealEvaluation zz = entityOrientation.Z * entityOrientation.Z;
        const RealEvaluation xy = entityOrientation.X * entityOrientation.Y;
        const RealEvaluation xz = entityOrientation.X * entityOrientation.Z;
        const RealEvaluation yz = entityOrientation.Y * entityOrientation.Z;
        const RealEvaluation xw = entityOrientation.X * entityOrientation.W;
        const RealEvaluation yw = entityOrientation.Y * entityOrientation.W;
        const RealEvaluation zw = entityOrientation.Z * entityOrientation.W;

        worldMatrix.M11 = (1.0f - (2.0f * (yy + zz))) * entityScale.X;
        worldMatrix.M12 = (2.0f * (xy + zw)) * entityScale.X;
        worldMatrix.M13 = (2.0f * (xz - yw)) * entityScale.X;
        worldMatrix.M14 = 0.0f;
        worldMatrix.M21 = (2.0f * (xy - zw)) * entityScale.Y;
        worldMatrix.M22 = (1.0f - (2.0f * (zz + xx))) * entityScale.Y;
        worldMatrix.M23 = (2.0f * (yz + xw)) * entityScale.Y;
        worldMatrix.M24 = 0.0f;
        worldMatrix.M31 = (2.0f * (xz + yw)) * entityScale.Z;
        worldMatrix.M32 = (2.0f * (yz - xw)) * entityScale.Z;
        worldMatrix.M33 = (1.0f - (2.0f * (yy + xx))) * entityScale.Z;
        worldMatrix.M34 = 0.0f;
        worldMatrix.M41 = entityPosition.X;
        worldMatrix.M42 = entityPosition.Y;
        worldMatrix.M43 = entityPosition.Z;
        worldMatrix.M44 = 1.0f;
    }

    /// Multiplies two row-vector matrices using the shared engine convention expected by the GameCube raster path.
    void GameCubeRasterRenderer::MultiplyMatrices(const float4x4& left, const float4x4& right, float4x4& result) {
        result.M11 = (((left.M11 * right.M11) + (left.M12 * right.M21)) + (left.M13 * right.M31)) + (left.M14 * right.M41);
        result.M12 = (((left.M11 * right.M12) + (left.M12 * right.M22)) + (left.M13 * right.M32)) + (left.M14 * right.M42);
        result.M13 = (((left.M11 * right.M13) + (left.M12 * right.M23)) + (left.M13 * right.M33)) + (left.M14 * right.M43);
        result.M14 = (((left.M11 * right.M14) + (left.M12 * right.M24)) + (left.M13 * right.M34)) + (left.M14 * right.M44);
        result.M21 = (((left.M21 * right.M11) + (left.M22 * right.M21)) + (left.M23 * right.M31)) + (left.M24 * right.M41);
        result.M22 = (((left.M21 * right.M12) + (left.M22 * right.M22)) + (left.M23 * right.M32)) + (left.M24 * right.M42);
        result.M23 = (((left.M21 * right.M13) + (left.M22 * right.M23)) + (left.M23 * right.M33)) + (left.M24 * right.M43);
        result.M24 = (((left.M21 * right.M14) + (left.M22 * right.M24)) + (left.M23 * right.M34)) + (left.M24 * right.M44);
        result.M31 = (((left.M31 * right.M11) + (left.M32 * right.M21)) + (left.M33 * right.M31)) + (left.M34 * right.M41);
        result.M32 = (((left.M31 * right.M12) + (left.M32 * right.M22)) + (left.M33 * right.M32)) + (left.M34 * right.M42);
        result.M33 = (((left.M31 * right.M13) + (left.M32 * right.M23)) + (left.M33 * right.M33)) + (left.M34 * right.M43);
        result.M34 = (((left.M31 * right.M14) + (left.M32 * right.M24)) + (left.M33 * right.M34)) + (left.M34 * right.M44);
        result.M41 = (((left.M41 * right.M11) + (left.M42 * right.M21)) + (left.M43 * right.M31)) + (left.M44 * right.M41);
        result.M42 = (((left.M41 * right.M12) + (left.M42 * right.M22)) + (left.M43 * right.M32)) + (left.M44 * right.M42);
        result.M43 = (((left.M41 * right.M13) + (left.M42 * right.M23)) + (left.M43 * right.M33)) + (left.M44 * right.M43);
        result.M44 = (((left.M41 * right.M14) + (left.M42 * right.M24)) + (left.M43 * right.M34)) + (left.M44 * right.M44);
    }

    /// Builds one authored model-view matrix through the generated platform-adapted float4x4 runtime.
    void GameCubeRasterRenderer::BuildModelViewMatrix(GameCubeFramePlan* framePlan, Entity* entity, float4x4& modelViewMatrix) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        }

        float4x4 worldMatrix;
        BuildWorldMatrix(entity, worldMatrix);
        MultiplyMatrices(worldMatrix, framePlan->View, modelViewMatrix);
    }

    /// Builds one intentionally wrong model-view matrix used only by the temporary capture simulation.
    void GameCubeRasterRenderer::BuildBadCaptureModelViewMatrix(GameCubeFramePlan* framePlan, Entity* entity, float4x4& modelViewMatrix) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        }

        float4x4 worldMatrix;
        BuildWorldMatrix(entity, worldMatrix);
        MultiplyMatrices(framePlan->View, worldMatrix, modelViewMatrix);
    }

    /// Returns whether one of the two simulated capture triangles should be emitted this frame.
    bool GameCubeRasterRenderer::ShouldDrawCaptureTriangle(uint32_t frameIndex, int32_t triangleIndex) const {
        const uint32_t phase = frameIndex % 7200U;
        if (phase >= 2100U && phase < 2280U) {
            return triangleIndex == 0;
        }

        if (phase >= 4200U && phase < 4380U) {
            return triangleIndex == 1;
        }

        if (phase >= 6200U && phase < 6440U) {
            return false;
        }

        return true;
    }

    /// Returns one per-frame scale factor used to simulate the old matrix explosions.
    float GameCubeRasterRenderer::GetCaptureDistortionScale(uint32_t frameIndex) const {
        const uint32_t phase = frameIndex % 7200U;
        if (phase >= 1200U && phase < 1440U) {
            return 1.18f;
        }

        if (phase >= 3200U && phase < 3440U) {
            return 0.84f;
        }

        if (phase >= 5200U && phase < 5440U) {
            return 1.2f;
        }

        return 1.0f;
    }

    /// Emits one temporary capture triangle through the intentionally bad transform path.
    void GameCubeRasterRenderer::DrawCaptureTriangle(GameCubeFramePlan* framePlan, Entity* entity, const float3& localA, const float3& localB, const float3& localC, uint32_t frameIndex, int32_t triangleIndex) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        }

        if (!ShouldDrawCaptureTriangle(frameIndex, triangleIndex)) {
            return;
        }

        const float distortionScale = GetCaptureDistortionScale(frameIndex);
        const float offsetX = triangleIndex == 0 ? -1.2f : -4.8f;
        const float baseOffsetY = triangleIndex == 0 ? 0.0f : 3.2f;
        const float offsetY = ((frameIndex % 1800U) < 900U ? 0.0f : 0.25f) + baseOffsetY;

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD104U);
#endif
        float4x4 modelViewMatrix;
        BuildBadCaptureModelViewMatrix(framePlan, entity, modelViewMatrix);
        modelViewMatrix.M41 += offsetX;
        modelViewMatrix.M42 += offsetY;
        modelViewMatrix.M11 *= distortionScale;
        modelViewMatrix.M22 *= distortionScale;
        modelViewMatrix.M33 *= distortionScale;

        Mtx nativeModelViewMatrix;
        CopyAffineMatrixToGx(modelViewMatrix, nativeModelViewMatrix);
        GX_LoadPosMtxImm(nativeModelViewMatrix, GX_PNMTX0);
        GX_SetCurrentMtx(GX_PNMTX0);

        ConfigurePipeline(false, false);
        GX_SetCullMode(GX_CULL_NONE);

        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3);
        GX_Position3f32(static_cast<float>(localA.X), static_cast<float>(localA.Y), static_cast<float>(localA.Z));
        GX_Color4u8(255, 255, 255, 255);
        GX_Position3f32(static_cast<float>(localB.X), static_cast<float>(localB.Y), static_cast<float>(localB.Z));
        GX_Color4u8(255, 255, 255, 255);
        GX_Position3f32(static_cast<float>(localC.X), static_cast<float>(localC.Y), static_cast<float>(localC.Z));
        GX_Color4u8(255, 255, 255, 255);
        GX_End();
    }

    /// Draws one authored runtime submesh through immediate GX triangle submission and the active entity transform.
    void GameCubeRasterRenderer::DrawSubmesh(GameCubeFramePlan* framePlan, RenderFrameDrawableSubmission* submission, GameCubeRuntimeModel* runtimeModel, RuntimeSubmesh* runtimeSubmesh, Entity* entity) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (submission == nullptr) {
            throw new ArgumentNullException("submission");
        } else if (runtimeModel == nullptr) {
            throw new ArgumentNullException("runtimeModel");
        } else if (runtimeSubmesh == nullptr) {
            throw new ArgumentNullException("runtimeSubmesh");
        } else if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        }

        float4x4 modelViewMatrix;
        BuildModelViewMatrix(framePlan, entity, modelViewMatrix);

        Mtx nativeModelViewMatrix;
        CopyAffineMatrixToGx(modelViewMatrix, nativeModelViewMatrix);
        GX_LoadPosMtxImm(nativeModelViewMatrix, GX_PNMTX0);
        GX_SetCurrentMtx(GX_PNMTX0);

        RuntimeMaterial* material = submission->get_Material();
        if (material == nullptr) {
            throw new InvalidOperationException("GameCube drawable submission requires a runtime material.");
        }

        GameCubeRuntimeMaterial* gameCubeRuntimeMaterial = static_cast<GameCubeRuntimeMaterial*>(material);
        if (gameCubeRuntimeMaterial == nullptr) {
            throw new InvalidOperationException("GameCube drawable submission requires a GameCubeRuntimeMaterial.");
        }

        const bool expectsTexture = !gameCubeRuntimeMaterial->GetTextureRelativePath().empty();
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD105U);
#endif
        GameCubeRuntimeTexture* boundTexture = expectsTexture
            ? ResolveBoundTexture(gameCubeRuntimeMaterial)
            : nullptr;
        if (expectsTexture && boundTexture == nullptr) {
            throw new InvalidOperationException("GameCube textured material requires one resolved runtime texture.");
        }

        GameCubeCachedMeshData* cachedMeshData = runtimeModel->CachedMeshData;
        if (cachedMeshData == nullptr) {
            throw new InvalidOperationException("GameCube drawable submission requires cached mesh data.");
        }

        const bool useTexturedBranch = boundTexture != nullptr;
        if (useTexturedBranch) {
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD106U);
#endif
            boundTexture->BindNativeTexture(GX_TEXMAP0);
        }

        const bool useLitBranch = UsesLitBranch(submission);
        if (useTexturedBranch && !HasLoggedFirstTexturedDraw) {
            HasLoggedFirstTexturedDraw = true;
        }

        GX_SetCullMode(ResolveGxCullMode(material->get_RenderState()->get_CullMode()));
        if (useLitBranch) {
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD107U);
#endif
            LoadNormalMatrix(nativeModelViewMatrix);
            ConfigureLitPipeline(useTexturedBranch, true);
            DrawCachedLitSubmesh(framePlan, entity, gameCubeRuntimeMaterial, cachedMeshData, runtimeSubmesh, useTexturedBranch);
        } else {
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD108U);
#endif
            ConfigurePipeline(useTexturedBranch, true);
            BindCachedMeshArrays(cachedMeshData, useTexturedBranch);
            DrawCachedSubmesh(gameCubeRuntimeMaterial, cachedMeshData, runtimeSubmesh, useTexturedBranch);
        }
    }

    /// Draws one unlit or textured cached submesh through indexed GX array submission.
    void GameCubeRasterRenderer::DrawCachedSubmesh(GameCubeRuntimeMaterial* material, GameCubeCachedMeshData* cachedMeshData, RuntimeSubmesh* runtimeSubmesh, bool useTexturedBranch) {
        if (material == nullptr) {
            throw new ArgumentNullException("material");
        } else if (cachedMeshData == nullptr) {
            throw new ArgumentNullException("cachedMeshData");
        } else if (runtimeSubmesh == nullptr) {
            throw new ArgumentNullException("runtimeSubmesh");
        } else if (cachedMeshData->Indices16 == nullptr || cachedMeshData->Indices16 == Array<uint16_t>::Empty() || cachedMeshData->Indices16->Length == 0) {
            throw new InvalidOperationException("GameCube cached mesh arrays must contain cached 16-bit indices.");
        }

        const int32_t indexStart = runtimeSubmesh->get_IndexStart();
        const int32_t indexCount = runtimeSubmesh->get_IndexCount();
        if (indexStart < 0 || indexCount <= 0 || indexStart + indexCount > cachedMeshData->Indices16->Length) {
            throw new InvalidOperationException("GameCube cached submesh ranges must stay within the cached index buffer.");
        }

        const GXColor baseColor = ConvertLightingColorToGx(material->GetBaseColor());
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, indexCount);
        for (int32_t indexOffset = 0; indexOffset < indexCount; indexOffset++) {
            const uint16_t cachedIndex = (*cachedMeshData->Indices16)[indexStart + indexOffset];
            GX_Position1x16(cachedIndex);
            GX_Color4u8(baseColor.r, baseColor.g, baseColor.b, baseColor.a);
            if (useTexturedBranch) {
                const GameCubePackedTexCoord2 packedTextureCoordinate = (*cachedMeshData->PackedTexCoords)[cachedIndex];
                const float2 textureCoordinate(packedTextureCoordinate.U, packedTextureCoordinate.V);
                GX_TexCoord2f32(static_cast<float>(textureCoordinate.X), static_cast<float>(textureCoordinate.Y));
            }
        }
        GX_End();
#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
        BenchmarkDrawCounter.Submitted();
#endif
    }

    /// Draws one lit cached submesh through the indexed GX lighting path.
    void GameCubeRasterRenderer::DrawCachedLitSubmesh(GameCubeFramePlan* framePlan, Entity* entity, GameCubeRuntimeMaterial* material, GameCubeCachedMeshData* cachedMeshData, RuntimeSubmesh* runtimeSubmesh, bool useTexturedBranch) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        } else if (entity == nullptr) {
            throw new ArgumentNullException("entity");
        } else if (material == nullptr) {
            throw new ArgumentNullException("material");
        } else if (cachedMeshData == nullptr) {
            throw new ArgumentNullException("cachedMeshData");
        } else if (runtimeSubmesh == nullptr) {
            throw new ArgumentNullException("runtimeSubmesh");
        } else if (!cachedMeshData->HasNormals || cachedMeshData->PackedNormals == nullptr || cachedMeshData->PackedNormals == Array<GameCubePackedNormal3>::Empty() || cachedMeshData->PackedNormals->Length == 0) {
            throw new InvalidOperationException("GameCube lit rendering requires cached packed mesh normals.");
        } else if (cachedMeshData->Indices16 == nullptr || cachedMeshData->Indices16 == Array<uint16_t>::Empty() || cachedMeshData->Indices16->Length == 0) {
            throw new InvalidOperationException("GameCube cached lit meshes must contain cached 16-bit indices.");
        }

        const int32_t indexStart = runtimeSubmesh->get_IndexStart();
        const int32_t indexCount = runtimeSubmesh->get_IndexCount();
        if (indexStart < 0 || indexCount <= 0 || indexStart + indexCount > cachedMeshData->Indices16->Length) {
            throw new InvalidOperationException("GameCube cached lit submesh ranges must stay within the cached index buffer.");
        }

        BindCachedMeshArrays(cachedMeshData, useTexturedBranch);
        GXLightObj lightObject;
        GXColor ambientColor;
        bool hasDirectionalLight = false;
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD109U);
#endif
        ConfigureDirectionalLight(framePlan, lightObject, ambientColor, hasDirectionalLight);
        const float3 baseColor = material->GetBaseColor();
        GX_SetChanMatColor(GX_COLOR0A0, ConvertLightingColorToGx(baseColor));

        if (!HasLoggedFirstLitDraw) {
            HasLoggedFirstLitDraw = true;
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD10AU);
#endif
            SYS_Report(
                "[GC] First lit draw: baseColor=(%.3f, %.3f, %.3f) textured=%d hasDirectional=%d ambientGx=(%u, %u, %u) indices=%ld\n",
                baseColor.X,
                baseColor.Y,
                baseColor.Z,
                useTexturedBranch ? 1 : 0,
                hasDirectionalLight ? 1 : 0,
                static_cast<unsigned int>(ambientColor.r),
                static_cast<unsigned int>(ambientColor.g),
                static_cast<unsigned int>(ambientColor.b),
                static_cast<long>(indexCount));
        }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD10BU);
#endif
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, indexCount);
        for (int32_t indexOffset = 0; indexOffset < indexCount; indexOffset++) {
            const uint16_t cachedIndex = (*cachedMeshData->Indices16)[indexStart + indexOffset];
            GX_Position1x16(cachedIndex);
            GX_Normal1x16(cachedIndex);
            if (useTexturedBranch) {
                const GameCubePackedTexCoord2 packedTextureCoordinate = (*cachedMeshData->PackedTexCoords)[cachedIndex];
                const float2 textureCoordinate(packedTextureCoordinate.U, packedTextureCoordinate.V);
                GX_TexCoord2f32(static_cast<float>(textureCoordinate.X), static_cast<float>(textureCoordinate.Y));
            }
        }
        GX_End();
#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
        BenchmarkDrawCounter.Submitted();
#endif
    }

    /// Draws one captured rounded rectangle through the current 2D GX path.
    void GameCubeRasterRenderer::RenderRoundedRect2D(GameCubeFramePlan* framePlan, const GameCubeRoundedRectDrawCommand& command) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD622U);
#endif
        IRoundedRectDrawable2D* drawable = command.Drawable;
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        if (!HasLoggedOverlayRectangle) {
            if (drawable == nullptr) {
                SYS_Report("[GC] Overlay first rectangle drawable=null\n");
            } else if (drawable->get_Parent() == nullptr) {
                SYS_Report("[GC] Overlay first rectangle parent=null\n");
            } else {
                const int2 firstRectangleSize = drawable->get_Size();
                const byte4 firstRectangleFillColor = drawable->get_FillColor();
                SYS_Report(
                    "[GC] Overlay first rectangle parentEnabled=%d hierarchyEnabled=%d size=(%ld,%ld) fill=(%u,%u,%u,%u)\n",
                    drawable->get_Parent()->get_Enabled() ? 1 : 0,
                    drawable->get_Parent()->get_IsHierarchyEnabled() ? 1 : 0,
                    static_cast<long>(firstRectangleSize.X),
                    static_cast<long>(firstRectangleSize.Y),
                    static_cast<unsigned int>(firstRectangleFillColor.X),
                    static_cast<unsigned int>(firstRectangleFillColor.Y),
                    static_cast<unsigned int>(firstRectangleFillColor.Z),
                    static_cast<unsigned int>(firstRectangleFillColor.W));
            }
            HasLoggedOverlayRectangle = true;
        }
#endif
        if (drawable == nullptr || drawable->get_Parent() == nullptr || !drawable->get_Parent()->get_Enabled()) {
            return;
        }

        int2 size = drawable->get_Size();
        if (size.X <= 0 || size.Y <= 0) {
            return;
        }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD623U);
#endif
        float4 clipRect;
        const bool hasClipRect = TryResolveClipRect(drawable->get_Parent(), clipRect);
        if (hasClipRect) {
            ApplyClipScissor(framePlan, clipRect);
        } else {
            GX_SetScissor(
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
        }

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD624U);
#endif
        Configure2DPipeline(false);
        const float3 position = drawable->get_Parent()->get_Position();
        const float horizontalScale = static_cast<float>(framePlan->PhysicalViewport.Z / framePlan->LogicalViewport.Z);
        const float verticalScale = static_cast<float>(framePlan->PhysicalViewport.W / framePlan->LogicalViewport.W);
        const float cornerScale = std::min(horizontalScale, verticalScale);
        float x = static_cast<float>(position.X);
        float y = static_cast<float>(position.Y);
        float width = static_cast<float>(size.X);
        float height = static_cast<float>(size.Y);
        TransformLogicalRectToPhysicalViewport(framePlan, x, y, width, height);
        const float radius = static_cast<float>(RealMath::Max(RealEvaluation(0), drawable->get_Radius())) * cornerScale;
        const float borderThickness = static_cast<float>(RealMath::Max(RealEvaluation(0), drawable->get_BorderThickness())) * cornerScale;
        const GXColor fillColor = ConvertByteColorToGx(drawable->get_FillColor());
        const GXColor borderColor = ConvertByteColorToGx(drawable->get_BorderColor());

#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
        ReportDirectFrameDiagnosticCode(0xD625U);
#endif
        if (borderColor.a != 0U && borderThickness > 0.0f) {
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD626U);
#endif
            DrawRoundedPolygon2D(
                x,
                y,
                width,
                height,
                radius,
                drawable->get_Corners(),
                borderColor);
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD627U);
#endif
        }

        const float innerX = x + borderThickness;
        const float innerY = y + borderThickness;
        const float innerWidth = width - (borderThickness * 2.0f);
        const float innerHeight = height - (borderThickness * 2.0f);
        if (fillColor.a != 0U && innerWidth > 0.0f && innerHeight > 0.0f) {
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD628U);
#endif
            DrawRoundedPolygon2D(
                innerX,
                innerY,
                innerWidth,
                innerHeight,
                std::max(0.0f, radius - borderThickness),
                drawable->get_Corners(),
                fillColor);
#if HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC
            ReportDirectFrameDiagnosticCode(0xD629U);
#endif
        }
    }

    /// Draws one captured sprite through the current 2D GX path.
    void GameCubeRasterRenderer::RenderSprite2D(GameCubeFramePlan* framePlan, const GameCubeSpriteDrawCommand& command) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        ISpriteDrawable2D* drawable = command.Drawable;
        if (drawable == nullptr || drawable->get_Parent() == nullptr || !drawable->get_Parent()->get_Enabled()) {
            return;
        }

        RuntimeTexture* runtimeTexture = drawable->get_Texture();
        GameCubeRuntimeTexture* texture = static_cast<GameCubeRuntimeTexture*>(runtimeTexture);
        if (texture == nullptr || !texture->HasNativeTextureObject()) {
            return;
        }

        float4 clipRect;
        if (TryResolveClipRect(drawable->get_Parent(), clipRect)) {
            ApplyClipScissor(framePlan, clipRect);
        } else {
            GX_SetScissor(
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
        }

        Configure2DPipeline(true);
        SpriteQuad2D quad = command.Geometry;
        TransformLogicalPointToPhysicalViewport(framePlan, quad.TopLeft);
        TransformLogicalPointToPhysicalViewport(framePlan, quad.TopRight);
        TransformLogicalPointToPhysicalViewport(framePlan, quad.BottomRight);
        TransformLogicalPointToPhysicalViewport(framePlan, quad.BottomLeft);
        DrawTransformedTexturedQuad2D(quad, drawable->get_SourceRect(), ConvertByteColorToGx(drawable->get_Color()), texture);
    }

    /// Draws one captured text drawable through the current 2D GX path.
    void GameCubeRasterRenderer::RenderText2D(GameCubeFramePlan* framePlan, const GameCubeTextDrawCommand& command) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        ITextDrawable2D* drawable = command.Drawable;
        if (drawable == nullptr || drawable->get_Parent() == nullptr || !drawable->get_Parent()->get_Enabled()) {
            return;
        }

        FontAsset* font = drawable->get_Font();
        if (font == nullptr || font->get_Texture() == nullptr) {
            return;
        }

        GameCubeRuntimeTexture* texture = static_cast<GameCubeRuntimeTexture*>(font->get_Texture());
        if (texture == nullptr || !texture->HasNativeTextureObject()) {
            return;
        }

        float4 clipRect;
        if (TryResolveClipRect(drawable->get_Parent(), clipRect)) {
            ApplyClipScissor(framePlan, clipRect);
        } else {
            GX_SetScissor(
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.X)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Y)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.Z)),
                static_cast<u32>(static_cast<float>(framePlan->PhysicalViewport.W)));
        }

        Configure2DPipeline(true);
        texture->BindNativeTexture(GX_TEXMAP0);

        const RealEvaluation fontScale = RealMath::Max(drawable->get_FontScale(), RealEvaluation(0.0001f));
        const std::string& content = ResolveTextLayoutContent(drawable, font, fontScale);
        std::vector<RealEvaluation>& lineOffsets = TextLineOffsetsScratch;
        lineOffsets.clear();
        lineOffsets.reserve(static_cast<std::size_t>(std::count(content.begin(), content.end(), '\n')) + 1U);
        std::string& currentLine = TextLineScratch;
        currentLine.clear();
        currentLine.reserve(content.size());
        for (const char character : content) {
            if (character == '\r') {
                continue;
            }

            if (character == '\n') {
                const RealEvaluation visibleLineWidth = TextLayoutAlignmentUtils::MeasureVisibleLineWidth(
                    currentLine,
                    font,
                    fontScale,
                    static_cast<RealEvaluation>(font->get_AtlasWidth()));
                lineOffsets.push_back(TextLayoutAlignmentUtils::ResolveHorizontalOffset(
                    drawable->get_Alignment(),
                    drawable->get_Size().X,
                    visibleLineWidth));
                currentLine.clear();
                continue;
            }

            currentLine.push_back(character);
        }

        const RealEvaluation trailingVisibleLineWidth = TextLayoutAlignmentUtils::MeasureVisibleLineWidth(
            currentLine,
            font,
            fontScale,
            static_cast<RealEvaluation>(font->get_AtlasWidth()));
        lineOffsets.push_back(TextLayoutAlignmentUtils::ResolveHorizontalOffset(
            drawable->get_Alignment(),
            drawable->get_Size().X,
            trailingVisibleLineWidth));

        const GXColor glyphColor = ConvertByteColorToGx(drawable->get_Color());
        const float3 position = drawable->get_Parent()->get_Position();
        const RealEvaluation baseX = RealMath::Round(position.X, MidpointRounding::AwayFromZero);
        const RealEvaluation baseY = RealMath::Round(position.Y, MidpointRounding::AwayFromZero);

        const float2 shadowOffset = drawable->get_ShadowOffset();
        if (shadowOffset.X != 0.0f || shadowOffset.Y != 0.0f) {
            const GXColor shadowColor = ConvertByteColorToGx(drawable->get_ShadowColor());
            DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, shadowOffset, shadowColor, lineOffsets);
        }

        const float outlineScale = static_cast<float>(drawable->get_OutlineScale());
        if (outlineScale > 0.0f) {
            const GXColor outlineColor = ConvertByteColorToGx(drawable->get_OutlineColor());
            DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, float2(-outlineScale, 0.0f), outlineColor, lineOffsets);
            DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, float2(outlineScale, 0.0f), outlineColor, lineOffsets);
            DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, float2(0.0f, -outlineScale), outlineColor, lineOffsets);
            DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, float2(0.0f, outlineScale), outlineColor, lineOffsets);
        }

        DrawTextGlyphPass2D(framePlan, font, texture, content, fontScale, baseX, baseY, float2(0.0f, 0.0f), glyphColor, lineOffsets);
    }

    /// Draws one already-resolved text layout at one authored effect offset and color without allocating frame-time state.
    void GameCubeRasterRenderer::DrawTextGlyphPass2D(GameCubeFramePlan* framePlan, FontAsset* font, GameCubeRuntimeTexture* texture, const std::string& content, RealEvaluation fontScale, RealEvaluation baseX, RealEvaluation baseY, const float2& passOffset, GXColor glyphColor, const std::vector<RealEvaluation>& lineOffsets) {
        const RealEvaluation lineHeight = RealMath::Max(RealEvaluation(font->get_LineHeight()) * fontScale, RealEvaluation(1));
        RealEvaluation offsetX = 0.0;
        RealEvaluation offsetY = 0.0;
        std::size_t lineIndex = 0U;
        RealEvaluation lineOffsetX = lineOffsets.empty() ? 0.0 : lineOffsets[0];

        for (int32_t index = 0; index < static_cast<int32_t>(content.size()); index++) {
            const char character = content[index];
            if (character == '\r') {
                continue;
            }

            if (character == '\n') {
                offsetY += lineHeight;
                offsetX = 0.0;
                lineIndex++;
                lineOffsetX = lineIndex < lineOffsets.size() ? lineOffsets[lineIndex] : 0.0;
                continue;
            }

            if (character == ' ') {
                offsetX += font->get_FontInfo()->get_SpaceWidth() * fontScale;
                continue;
            }

            FontChar glyph;
            if (!font->get_Characters()->TryGetValue(character, glyph)) {
                continue;
            }

            float glyphX = static_cast<float>(baseX + lineOffsetX + passOffset.X + offsetX);
            float glyphY = static_cast<float>(baseY + passOffset.Y + RealMath::Round(offsetY, MidpointRounding::AwayFromZero) + (glyph.OffsetY * fontScale));
            float glyphWidth = static_cast<float>(glyph.SourceRect.Z * font->get_AtlasWidth() * fontScale);
            float glyphHeight = static_cast<float>(glyph.SourceRect.W * font->get_AtlasHeight() * fontScale);
            TransformLogicalRectToPhysicalViewport(framePlan, glyphX, glyphY, glyphWidth, glyphHeight);
            DrawTexturedQuad2D(
                glyphX,
                glyphY,
                glyphWidth,
                glyphHeight,
                glyph.SourceRect,
                glyphColor,
                texture);

            const RealEvaluation advanceWidth = glyph.AdvanceWidth > 0.0f
                ? glyph.AdvanceWidth * fontScale
                : glyphWidth;
            offsetX += advanceWidth;
        }
    }

    /// Resolves reusable text-layout content for one text drawable, rebuilding wrapped text only when authored inputs change.
    const std::string& GameCubeRasterRenderer::ResolveTextLayoutContent(ITextDrawable2D* drawable, FontAsset* font, RealEvaluation fontScale) {
        if (drawable == nullptr) {
            throw new ArgumentNullException("drawable");
        } else if (font == nullptr) {
            throw new ArgumentNullException("font");
        }

        const HeCppString sourceText = drawable->get_Text();
        const bool wrapText = drawable->get_WrapText();
        const int32_t maxWidth = wrapText
            ? std::max(1, static_cast<int32_t>(RealMath::Round(drawable->get_Size().X / fontScale, MidpointRounding::AwayFromZero)))
            : 0;
        for (CachedTextLayoutEntry& cachedTextLayout : CachedTextLayouts) {
            if (cachedTextLayout.Drawable != drawable) {
                continue;
            }

            cachedTextLayout.LastFrameUsed = ActiveTextLayoutFrameId;
            if (cachedTextLayout.Font == font
                && cachedTextLayout.MaxWidth == maxWidth
                && cachedTextLayout.SourceText == sourceText) {
                return cachedTextLayout.WrappedText;
            }

            cachedTextLayout.Font = font;
            cachedTextLayout.MaxWidth = maxWidth;
            cachedTextLayout.SourceText = sourceText;
            cachedTextLayout.WrappedText = wrapText
                ? TextLayoutUtils::WrapText(cachedTextLayout.SourceText, font, maxWidth).raw()
                : cachedTextLayout.SourceText.raw();
            return cachedTextLayout.WrappedText;
        }

        CachedTextLayouts.push_back(CachedTextLayoutEntry {
            drawable,
            font,
            maxWidth,
            sourceText,
            wrapText ? TextLayoutUtils::WrapText(sourceText, font, maxWidth).raw() : sourceText.raw(),
            ActiveTextLayoutFrameId
        });
        return CachedTextLayouts.back().WrappedText;
    }

    /// Discards wrapped-text cache entries that were not used by the active overlay frame.
    void GameCubeRasterRenderer::PruneTextLayoutCache() {
        CachedTextLayouts.erase(
            std::remove_if(
                CachedTextLayouts.begin(),
                CachedTextLayouts.end(),
                [this](const CachedTextLayoutEntry& cachedTextLayout) {
                    return cachedTextLayout.LastFrameUsed != ActiveTextLayoutFrameId;
                }),
            CachedTextLayouts.end());
    }

    /// Emits one untextured screen-space quad in pixel coordinates.
    void GameCubeRasterRenderer::DrawSolidQuad2D(float x, float y, float width, float height, GXColor color) {
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(x, y, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_Position3f32(x + width, y, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_Position3f32(x + width, y + height, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_Position3f32(x, y + height, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_End();
    }

    /// Emits one rounded screen-space convex polygon in pixel coordinates.
    void GameCubeRasterRenderer::DrawRoundedPolygon2D(float x, float y, float width, float height, float radius, RoundedRectCorners corners, GXColor color) {
        if (width <= 0.0f || height <= 0.0f) {
            return;
        }

        BuildRoundedRectOutline(x, y, width, height, radius, corners, RoundedRectOutlineScratch);
        if (RoundedRectOutlineScratch.size() < 3U) {
            return;
        }

        const std::vector<float2>& outline = RoundedRectOutlineScratch;
        const float centerX = x + (width * 0.5f);
        const float centerY = y + (height * 0.5f);
        GX_Begin(GX_TRIANGLEFAN, GX_VTXFMT0, static_cast<u16>(outline.size() + 2U));
        GX_Position3f32(centerX, centerY, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        for (std::size_t vertexIndex = 0; vertexIndex < outline.size(); vertexIndex++) {
            GX_Position3f32(static_cast<float>(outline[vertexIndex].X), static_cast<float>(outline[vertexIndex].Y), 0.0f);
            GX_Color4u8(color.r, color.g, color.b, color.a);
        }
        GX_Position3f32(static_cast<float>(outline[0].X), static_cast<float>(outline[0].Y), 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_End();
    }

    /// Builds one clockwise rounded-rectangle outline in screen-space coordinates.
    void GameCubeRasterRenderer::BuildRoundedRectOutline(float x, float y, float width, float height, float radius, RoundedRectCorners corners, std::vector<float2>& outline) {
        outline.clear();
        const float clampedRadius = std::min(radius, std::min(width * 0.5f, height * 0.5f));
        const bool topLeftRounded = HasRoundedCorner(corners, RoundedRectCorners::TopLeft) && clampedRadius > 0.0f;
        const bool topRightRounded = HasRoundedCorner(corners, RoundedRectCorners::TopRight) && clampedRadius > 0.0f;
        const bool bottomRightRounded = HasRoundedCorner(corners, RoundedRectCorners::BottomRight) && clampedRadius > 0.0f;
        const bool bottomLeftRounded = HasRoundedCorner(corners, RoundedRectCorners::BottomLeft) && clampedRadius > 0.0f;

        outline.emplace_back(topLeftRounded ? x + clampedRadius : x, y);
        if (topRightRounded) {
            outline.emplace_back(x + width - clampedRadius, y);
            AppendCornerArc(outline, x + width - clampedRadius, y + clampedRadius, clampedRadius, -1.57079632679f, 0.0f, true);
        } else {
            outline.emplace_back(x + width, y);
        }

        if (bottomRightRounded) {
            outline.emplace_back(x + width, y + height - clampedRadius);
            AppendCornerArc(outline, x + width - clampedRadius, y + height - clampedRadius, clampedRadius, 0.0f, 1.57079632679f, true);
        } else {
            outline.emplace_back(x + width, y + height);
        }

        if (bottomLeftRounded) {
            outline.emplace_back(x + clampedRadius, y + height);
            AppendCornerArc(outline, x + clampedRadius, y + height - clampedRadius, clampedRadius, 1.57079632679f, 3.14159265359f, true);
        } else {
            outline.emplace_back(x, y + height);
        }

        if (topLeftRounded) {
            outline.emplace_back(x, y + clampedRadius);
            AppendCornerArc(outline, x + clampedRadius, y + clampedRadius, clampedRadius, 3.14159265359f, 4.71238898038f, true);
        } else {
            outline.emplace_back(x, y);
        }
    }

    /// Appends one clockwise corner arc into the outline builder.
    void GameCubeRasterRenderer::AppendCornerArc(std::vector<float2>& outline, float centerX, float centerY, float radius, float startAngle, float endAngle, bool skipFirstPoint) {
        constexpr int ArcSegments = 8;
        const int startIndex = skipFirstPoint ? 1 : 0;
        for (int segmentIndex = startIndex; segmentIndex <= ArcSegments; segmentIndex++) {
            const float interpolation = static_cast<float>(segmentIndex) / static_cast<float>(ArcSegments);
            const float angle = startAngle + ((endAngle - startAngle) * interpolation);
            outline.emplace_back(
                centerX + (std::cos(angle) * radius),
                centerY + (std::sin(angle) * radius));
        }
    }

    /// Resolves whether the authored corner mask includes one specific corner.
    bool GameCubeRasterRenderer::HasRoundedCorner(RoundedRectCorners corners, RoundedRectCorners corner) const {
        return (static_cast<int32_t>(corners) & static_cast<int32_t>(corner)) != 0;
    }

    /// Emits one textured screen-space quad in pixel coordinates.
    void GameCubeRasterRenderer::DrawTexturedQuad2D(float x, float y, float width, float height, const float4& sourceRect, GXColor color, GameCubeRuntimeTexture* texture) {
        if (texture == nullptr) {
            throw new ArgumentNullException("texture");
        }

        texture->BindNativeTexture(GX_TEXMAP0);
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(x, y, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X), static_cast<float>(sourceRect.Y));
        GX_Position3f32(x + width, y, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X + sourceRect.Z), static_cast<float>(sourceRect.Y));
        GX_Position3f32(x + width, y + height, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X + sourceRect.Z), static_cast<float>(sourceRect.Y + sourceRect.W));
        GX_Position3f32(x, y + height, 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X), static_cast<float>(sourceRect.Y + sourceRect.W));
        GX_End();
    }

    /// Emits exact screen-space corners in the same order as their source texture coordinates.
    void GameCubeRasterRenderer::DrawTransformedTexturedQuad2D(const SpriteQuad2D& quad, const float4& sourceRect, GXColor color, GameCubeRuntimeTexture* texture) {
        if (texture == nullptr) {
            throw new ArgumentNullException("texture");
        }

        texture->BindNativeTexture(GX_TEXMAP0);

        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(static_cast<float>(quad.TopLeft.X), static_cast<float>(quad.TopLeft.Y), 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X), static_cast<float>(sourceRect.Y));
        GX_Position3f32(static_cast<float>(quad.TopRight.X), static_cast<float>(quad.TopRight.Y), 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X + sourceRect.Z), static_cast<float>(sourceRect.Y));
        GX_Position3f32(static_cast<float>(quad.BottomRight.X), static_cast<float>(quad.BottomRight.Y), 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X + sourceRect.Z), static_cast<float>(sourceRect.Y + sourceRect.W));
        GX_Position3f32(static_cast<float>(quad.BottomLeft.X), static_cast<float>(quad.BottomLeft.Y), 0.0f);
        GX_Color4u8(color.r, color.g, color.b, color.a);
        GX_TexCoord2f32(static_cast<float>(sourceRect.X), static_cast<float>(sourceRect.Y + sourceRect.W));
        GX_End();
    }

    /// Resolves the active clip rectangle for one 2D drawable by intersecting ancestor clip regions.
    bool GameCubeRasterRenderer::TryResolveClipRect(Entity* entity, float4& clipRect) {
        if (entity == nullptr) {
            return false;
        }

        bool hasClip = false;
        Entity* current = entity;
        while (current != nullptr) {
            List<Component*>* components = current->get_Components();
            if (components != nullptr) {
                for (int32_t componentIndex = 0; componentIndex < components->get_Count(); componentIndex++) {
                    ClipRectComponent* clipComponent = dynamic_cast<ClipRectComponent*>((*components)[componentIndex]);
                    if (clipComponent == nullptr) {
                        continue;
                    }

                    float4 currentClipRect = clipComponent->GetClipRect();
                    if (!hasClip) {
                        clipRect = currentClipRect;
                        hasClip = true;
                        continue;
                    }

                    const RealEvaluation left = std::max(clipRect.X, currentClipRect.X);
                    const RealEvaluation top = std::max(clipRect.Y, currentClipRect.Y);
                    const RealEvaluation right = std::min(clipRect.X + clipRect.Z, currentClipRect.X + currentClipRect.Z);
                    const RealEvaluation bottom = std::min(clipRect.Y + clipRect.W, currentClipRect.Y + currentClipRect.W);
                    clipRect = float4(left, top, RealMath::Max(RealEvaluation(0), right - left), RealMath::Max(RealEvaluation(0), bottom - top));
                }
            }

            current = current->get_Parent();
        }

        return hasClip;
    }

    /// Applies one resolved clip rectangle as the active GX scissor state.
    void GameCubeRasterRenderer::ApplyClipScissor(GameCubeFramePlan* framePlan, const float4& clipRect) {
        if (framePlan == nullptr) {
            throw new ArgumentNullException("framePlan");
        }

        float x = static_cast<float>(clipRect.X);
        float y = static_cast<float>(clipRect.Y);
        float width = static_cast<float>(clipRect.Z);
        float height = static_cast<float>(clipRect.W);
        TransformLogicalRectToPhysicalViewport(framePlan, x, y, width, height);
        const int32_t viewportLeft = static_cast<int32_t>(static_cast<float>(framePlan->PhysicalViewport.X));
        const int32_t viewportTop = static_cast<int32_t>(static_cast<float>(framePlan->PhysicalViewport.Y));
        const int32_t viewportRight = viewportLeft + static_cast<int32_t>(static_cast<float>(framePlan->PhysicalViewport.Z));
        const int32_t viewportBottom = viewportTop + static_cast<int32_t>(static_cast<float>(framePlan->PhysicalViewport.W));
        const int32_t left = std::max(viewportLeft, viewportLeft + static_cast<int32_t>(std::floor(x)));
        const int32_t top = std::max(viewportTop, viewportTop + static_cast<int32_t>(std::floor(y)));
        const int32_t right = std::min(viewportRight, viewportLeft + static_cast<int32_t>(std::ceil(x + width)));
        const int32_t bottom = std::min(viewportBottom, viewportTop + static_cast<int32_t>(std::ceil(y + height)));
        const u32 scissorWidth = right > left ? static_cast<u32>(right - left) : 0U;
        const u32 scissorHeight = bottom > top ? static_cast<u32>(bottom - top) : 0U;
        GX_SetScissor(static_cast<u32>(left), static_cast<u32>(top), scissorWidth, scissorHeight);
    }
}
