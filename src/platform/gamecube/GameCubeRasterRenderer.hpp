#pragma once

#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
#include "platform/gamecube/profiling/GameCubeBenchmarkDrawCounter.hpp"
#endif
#include "SpriteQuad2D.hpp"
#include <cstdint>
#include <string>
#include <vector>

#include <gccore.h>

#include "MaterialCullMode.hpp"
#include "RoundedRectCorners.hpp"
#include "float2.hpp"

class CameraClearSettings;
class Entity;
class FontAsset;
class ITextDrawable2D;
class RenderFrameDrawableSubmission;
class RuntimeMaterial;
class RuntimeTexture;
class RuntimeSubmesh;
class byte4;
class float3;
class float4;
class float4x4;

namespace helengine::gamecube {
    class GameCubeCachedMeshData;
    class GameCubeFramePlan;
    class GameCubeMeshCache;
    class GameCubeRenderManager2D;
    class GameCubeRuntimeMaterial;
    class GameCubeRuntimeModel;
    class GameCubeRuntimeTexture;
    struct GameCubeRoundedRectDrawCommand;
    struct GameCubeSpriteDrawCommand;
    struct GameCubeTextDrawCommand;

    /// Owns the first narrow GX execution path for authored opaque 3D meshes.
    class GameCubeRasterRenderer {
    public:
        /// Creates the raster renderer with a shared runtime-model cache.
        explicit GameCubeRasterRenderer(GameCubeMeshCache* meshCache);

        /// Draws one extracted camera frame through GX and reports whether this frame claimed scene presentation ownership.
        bool DrawFrame(GameCubeFramePlan* framePlan);

        /// Establishes the viewport and scissor for a camera whose frame contains only 2D content.
        void PrepareOverlayViewport(GameCubeFramePlan* framePlan);

        /// Starts the shared overlay frame so text-layout cache state remains valid across every camera plan.
        void BeginOverlayFrame();

        /// Completes the shared overlay frame and discards text-layout cache entries not used by any camera plan.
        void EndOverlayFrame();

        /// Draws the captured 2D overlay drawables for the current frame through GX using the active frame-plan camera to resolve 2D-only background clears.
        void Render2D(GameCubeFramePlan* framePlan, const GameCubeRenderManager2D& renderManager2D);
        /// Consumes the borrowed engine indicator after every camera, with full physical GX state.
        void RenderDebugBuildIndicator(GameCubeRenderManager2D& renderManager2D, uint16_t width, uint16_t height);
#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
        /// Resets only benchmark submission proof at the start of the actual manager Draw.
        void ResetBenchmarkDraws() { BenchmarkDrawCounter.Reset(); }
        std::uint32_t GetBenchmarkDraws() const { return BenchmarkDrawCounter.Draws(); }
        bool BenchmarkDrawOverflowed() const { return BenchmarkDrawCounter.Overflowed(); }
#endif
    private:
        /// Owns text used by native drawing, with wrapping reused until authored inputs change.
        struct CachedTextLayoutEntry {
            /// Drawable instance that owns the cached text state.
            ITextDrawable2D* Drawable;

            /// Font asset used when the native text was last rebuilt.
            FontAsset* Font;

            /// Pixel width constraint used for wrapping, or zero for unwrapped text.
            int32_t MaxWidth;

            /// Source text captured with its managed null state during the last rebuild.
            HeCppString SourceText;

            /// Native drawing content, copied from the source or the managed wrapping result.
            std::string WrappedText;

            /// Render2D frame id that last touched this cache entry.
            uint32_t LastFrameUsed;
        };

#if HELENGINE_GAMECUBE_BENCHMARK_BASELINE || HELENGINE_GAMECUBE_BENCHMARK_TRACE
        GameCubeBenchmarkDrawCounter BenchmarkDrawCounter;
#endif
        /// Shared runtime-model cache used by the draw path.
        GameCubeMeshCache* MeshCache;

        /// Tracks whether the renderer already logged the first textured 3D draw for runtime diagnosis.
        bool HasLoggedFirstTexturedDraw;

        /// Tracks whether the renderer already reported the first resolved fixed-function lighting state.
        bool HasLoggedFirstLightingState;

        /// Tracks whether the renderer already reported the first lit-material draw inputs.
        bool HasLoggedFirstLitDraw;

        /// Tracks whether the direct-diagnostic build submitted its fixed opaque 2D GX probe.
        bool HasSubmittedOverlayGxProbe;

        /// Tracks whether the direct-diagnostic build reported its first captured overlay rectangle state.
        bool HasLoggedOverlayRectangle;

        /// Tracks whether the direct-diagnostic build reported the first camera-zero overlay queue summary.
        bool HasLoggedOverlayQueueSummary;

        /// Tracks the distinct camera-order classes already reported by direct renderer diagnostics.
        uint8_t ReportedCameraPlanClasses;

        /// Persistent wrapped-text cache reused across overlay frames for stable menu labels.
        std::vector<CachedTextLayoutEntry> CachedTextLayouts;

        /// Scratch per-line alignment offsets reused across 2D text draws to avoid rebuilding vector capacity every frame.
        std::vector<RealEvaluation> TextLineOffsetsScratch;

        /// Scratch line content reused while measuring aligned 2D text.
        std::string TextLineScratch;

        /// Scratch rounded-rectangle outline reused across 2D shape draws to avoid per-call heap churn.
        std::vector<float2> RoundedRectOutlineScratch;

        /// Identifies the active Render2D frame while text-layout cache pruning runs.
        uint32_t ActiveTextLayoutFrameId;

        /// Configures the GX state used by the current opaque mesh path.
        void ConfigurePipeline(bool useTexturedBranch, bool useIndexedGeometry);

        /// Configures the GX state used by the indexed lit mesh path with GX fixed-function lighting enabled.
        void ConfigureLitPipeline(bool useTexturedBranch, bool useIndexedGeometry);

        /// Binds the cached mesh arrays used by the indexed GameCube draw path.
        void BindCachedMeshArrays(GameCubeCachedMeshData* cachedMeshData, bool useTexturedBranch);

        /// Configures one GX directional-light state block from the extracted render-frame lighting inputs.
        void ConfigureDirectionalLight(GameCubeFramePlan* framePlan, GXLightObj& lightObject, GXColor& ambientColor, bool& hasDirectionalLight);

        /// Converts the authored runtime clear settings into the presented GX clear color.
        GXColor ResolveClearColor(CameraClearSettings clearSettings);

        /// Converts the authored runtime clear depth into GX packed depth.
        uint32_t ResolveClearDepth(CameraClearSettings clearSettings);

        /// Loads the viewport-relative orthographic projection without replacing the camera viewport or scissor established by its frame pass.
        void Configure2DProjection(GameCubeFramePlan* framePlan);

        /// Configures the GX state used by the current 2D overlay path.
        void Configure2DPipeline(bool useTexturedBranch);

        /// Copies one generated affine matrix directly into a GX position matrix without runtime reinterpretation.
        void CopyAffineMatrixToGx(const float4x4& source, Mtx& destination);

        /// Copies one generated projection matrix into the GX projection upload layout.
        void CopyProjectionMatrixToGx(const float4x4& source, Mtx44& destination);

        /// Maps one logical 2D rectangle from shared-engine viewport space into the active physical GameCube viewport.
        void TransformLogicalRectToPhysicalViewport(GameCubeFramePlan* framePlan, float& x, float& y, float& width, float& height) const;

        /// Maps one generated sprite point while preserving the configured engine arithmetic.
        void TransformLogicalPointToPhysicalViewport(GameCubeFramePlan* framePlan, float2& point) const;

        /// Loads one GX normal matrix derived from the current authored model-view transform so fixed-function lighting stays in view space.
        void LoadNormalMatrix(const Mtx& modelViewMatrix);

        /// Resolves whether one submission should use the lit branch for the current checkpoint.
        bool UsesLitBranch(RenderFrameDrawableSubmission* submission);

        /// Resolves one GameCube-native runtime texture from the current material graph when present.
        GameCubeRuntimeTexture* ResolveBoundTexture(GameCubeRuntimeMaterial* material);

        /// Maps the shared material cull-mode contract onto the reversed GX face-culling convention.
        u8 ResolveGxCullMode(MaterialCullMode cullMode);

        /// Converts a normalized RGB lighting value into a GX color with full alpha.
        GXColor ConvertLightingColorToGx(float3 color);

        /// Converts one shared-engine byte color into a GX color.
        GXColor ConvertByteColorToGx(const byte4& color);

        /// Transforms one world-space direction through the frame-plan view rotation so GX lighting receives a view-space light direction.
        float3 TransformDirectionToViewSpace(const float3& direction, const float4x4& viewMatrix);

        /// Builds one authored world matrix through the generated platform-adapted float4x4 runtime.
        void BuildWorldMatrix(Entity* entity, float4x4& worldMatrix);

        /// Multiplies two row-vector matrices using the shared engine convention expected by the GameCube raster path.
        void MultiplyMatrices(const float4x4& left, const float4x4& right, float4x4& result);

        /// Builds one authored model-view matrix through the generated platform-adapted float4x4 runtime.
        void BuildModelViewMatrix(GameCubeFramePlan* framePlan, Entity* entity, float4x4& modelViewMatrix);

        /// Builds one intentionally wrong model-view matrix used only by the temporary capture simulation.
        void BuildBadCaptureModelViewMatrix(GameCubeFramePlan* framePlan, Entity* entity, float4x4& modelViewMatrix);

        /// Returns whether one of the two simulated capture triangles should be emitted this frame.
        bool ShouldDrawCaptureTriangle(uint32_t frameIndex, int32_t triangleIndex) const;

        /// Returns one per-frame scale factor used to simulate the old matrix explosions.
        float GetCaptureDistortionScale(uint32_t frameIndex) const;

        /// Emits one temporary capture triangle through the intentionally bad transform path.
        void DrawCaptureTriangle(GameCubeFramePlan* framePlan, Entity* entity, const float3& localA, const float3& localB, const float3& localC, uint32_t frameIndex, int32_t triangleIndex);

        /// Draws one unlit or textured cached submesh through indexed GX array submission.
        void DrawCachedSubmesh(GameCubeRuntimeMaterial* material, GameCubeCachedMeshData* cachedMeshData, RuntimeSubmesh* runtimeSubmesh, bool useTexturedBranch);

        /// Draws one lit cached submesh through the indexed GX lighting path.
        void DrawCachedLitSubmesh(GameCubeFramePlan* framePlan, Entity* entity, GameCubeRuntimeMaterial* material, GameCubeCachedMeshData* cachedMeshData, RuntimeSubmesh* runtimeSubmesh, bool useTexturedBranch);

        /// Draws one authored runtime submesh through immediate GX triangle submission and the active entity transform.
        void DrawSubmesh(GameCubeFramePlan* framePlan, RenderFrameDrawableSubmission* submission, GameCubeRuntimeModel* runtimeModel, RuntimeSubmesh* runtimeSubmesh, Entity* entity);

        /// Draws one captured rounded rectangle through the current 2D GX path.
        void RenderRoundedRect2D(GameCubeFramePlan* framePlan, const GameCubeRoundedRectDrawCommand& command);

        /// Draws one captured sprite through the current 2D GX path.
        void RenderSprite2D(GameCubeFramePlan* framePlan, const GameCubeSpriteDrawCommand& command);

        /// Draws one captured text drawable through the current 2D GX path.
        void RenderText2D(GameCubeFramePlan* framePlan, const GameCubeTextDrawCommand& command);

        /// Draws one already-resolved text layout at one authored effect offset and color without allocating frame-time state.
        void DrawTextGlyphPass2D(GameCubeFramePlan* framePlan, FontAsset* font, GameCubeRuntimeTexture* texture, const std::string& content, RealEvaluation fontScale, RealEvaluation baseX, RealEvaluation baseY, const float2& passOffset, GXColor glyphColor, const std::vector<RealEvaluation>& lineOffsets);

        /// Resolves reusable text-layout content for one text drawable, rebuilding wrapped text only when authored inputs change.
        const std::string& ResolveTextLayoutContent(ITextDrawable2D* drawable, FontAsset* font, RealEvaluation fontScale);

        /// Discards wrapped-text cache entries that were not used by the active overlay frame.
        void PruneTextLayoutCache();

        /// Emits one untextured screen-space quad in pixel coordinates.
        void DrawSolidQuad2D(float x, float y, float width, float height, GXColor color);

        /// Emits one rounded screen-space convex polygon in pixel coordinates.
        void DrawRoundedPolygon2D(float x, float y, float width, float height, float radius, RoundedRectCorners corners, GXColor color);

        /// Builds one clockwise rounded-rectangle outline in screen-space coordinates.
        void BuildRoundedRectOutline(float x, float y, float width, float height, float radius, RoundedRectCorners corners, std::vector<float2>& outline);

        /// Appends one clockwise corner arc into the outline builder.
        void AppendCornerArc(std::vector<float2>& outline, float centerX, float centerY, float radius, float startAngle, float endAngle, bool skipFirstPoint);

        /// Resolves whether the authored corner mask includes one specific corner.
        bool HasRoundedCorner(RoundedRectCorners corners, RoundedRectCorners corner) const;

        /// Emits one textured screen-space quad in pixel coordinates.
        void DrawTexturedQuad2D(float x, float y, float width, float height, const float4& sourceRect, GXColor color, GameCubeRuntimeTexture* texture);

        /// Emits one textured screen-space quad in pixel coordinates after applying one centered 2D rotation.
        void DrawTransformedTexturedQuad2D(const SpriteQuad2D& quad, const float4& sourceRect, GXColor color, GameCubeRuntimeTexture* texture);

        /// Resolves the active clip rectangle for one 2D drawable by intersecting ancestor clip regions.
        bool TryResolveClipRect(Entity* entity, float4& clipRect);

        /// Applies one resolved clip rectangle as the active GX scissor state.
        void ApplyClipScissor(GameCubeFramePlan* framePlan, const float4& clipRect);
    };
}
