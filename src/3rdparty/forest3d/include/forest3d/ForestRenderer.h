#pragma once

// =============================================================================
// forest3d — Core OpenGL 4.5 Real-Time Forest Landscape Renderer
// =============================================================================

#include "forest3d/PakLoader.h"
#include "forest3d/SceneData.h"
#include "forest3d/Types.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace forest3d {

using GlGetProcAddressFn = void* (*)(const char*);

struct CameraState {
    float pos[3]    = {0.0f, 50.0f, 150.0f};
    float target[3] = {0.0f, 10.0f, 0.0f};
    float up[3]     = {0.0f, 1.0f, 0.0f};
    float fovDeg    = 50.0f;
    float nearPlane = 0.5f;
    float farPlane  = 80000.0f;
};

struct FrameStats {
    // Per-pass GPU timings (milliseconds via GL_TIME_ELAPSED)
    float terrainMs  = 0.0f;
    float hizMs      = 0.0f;
    float cullMs     = 0.0f;
    float shadowMs   = 0.0f;
    float treeGeomMs = 0.0f;
    float impostorMs = 0.0f;
    float ssaoMs     = 0.0f;
    float skyPostMs  = 0.0f;
    float totalGpuMs = 0.0f;

    // Visibility & instance counts
    uint32_t totalInstances    = 0;
    uint32_t scatteredInstances = 0;
    uint32_t visibleLod[4]     = {0, 0, 0, 0};
    uint32_t visibleTotal      = 0;
    uint32_t terrainPatches    = 0;

    // Approximate GPU VRAM breakdown (bytes)
    uint64_t vramGeometryBytes   = 0;
    uint64_t vramTextureBytes    = 0;
    uint64_t vramInstanceBytes   = 0;
    uint64_t vramTerrainBytes    = 0;
    uint64_t vramGridBytes       = 0;
    uint64_t vramRenderTargetBytes = 0;
    uint64_t vramTotalBytes      = 0;
};

struct HighQualityStillOptions {
    int   samples           = 16;
    float lodBiasMultiplier = 2.8f;
    int   shadowMapSize     = 4096;
    float sunDiscRadiusDeg  = 0.55f;
};

class ForestRenderer {
public:
    ForestRenderer();
    ~ForestRenderer();

    ForestRenderer(const ForestRenderer&) = delete;
    ForestRenderer& operator=(const ForestRenderer&) = delete;

    // Initialize OpenGL 4.5 function pointers, shaders, samplers, and internal buffers.
    // Must be called with an active OpenGL 4.5+ Core context.
    bool initialize(GlGetProcAddressFn getProc, std::string* outError = nullptr);
    void shutdown();
    bool isInitialized() const noexcept;

    // Upload baked trees.pak assets to GPU (single merged VBO/EBO + bucketed GL_TEXTURE_2D_ARRAYs).
    // Optionally frees CPU payloads inside `pak` after upload.
    bool loadAssetPack(PakAssetData& pak, bool releaseCpuPayloads = true, std::string* outError = nullptr);
    bool loadAssetPack(const std::string& pakPath, std::string* outError = nullptr);
    bool isAssetPackLoaded() const noexcept;
    SpeciesMapper& speciesMapper() noexcept;
    const SpeciesMapper& speciesMapper() const noexcept;

    // Upload 32-slot per-instance tint palette (0xRRGGBBAA sRGB via packTintRgba(); slot 0 is untinted).
    // Converted to linear RGB on upload; alpha modulates per-slot tint weight (0..255 -> 0..1).
    void setTintPalette(const std::array<uint32_t, 32>& rgba);
    // Optional per-PakSpeciesDesc (0..63) tint ID (0..31) applied to GPU-scattered 2 m saplings.
    void setSaplingSpeciesTintIds(const std::array<uint8_t, 64>& tintIds);

    // Load terrain textures from EcoViz Resources directory (procedural fallback if missing).
    void setTerrainTextureDir(const std::string& dirPath);

    // Upload terrain heightfield (auto-downsamples if larger than 4096 px per axis).
    bool setTerrain(const TerrainData& terrain, std::string* outError = nullptr);

    // Optional 2D RGBA GIS overlay draped on terrain (opacity 0..1).
    void setOverlay(const OverlayImage& overlay);
    void clearOverlay();

    // Upload tiled 16-byte TreeInstance SSBO (1.5M+ trees = ~24 MB, <5 ms upload).
    bool setInstances(const std::vector<TreeTileHeader>& tiles,
                      const std::vector<TreeInstance>& instances,
                      std::string* outError = nullptr);

    // Upload optional 2x2 m UnderstoryCell and SaplingCellGPU 2D textures.
    void setUnderstoryGrid(const UnderstoryGridData& grid);
    void setSaplingGrid(const SaplingGridData& grid);

    // Convenience: upload complete SceneData bundle.
    bool loadScene(const SceneData& scene, std::string* outError = nullptr, bool applyDefaultSettings = true);

    // Render settings & debug overrides
    RenderSettings& settings() noexcept;
    const RenderSettings& settings() const noexcept;
    void setForceLod(int lod);  // -1 = automatic distance LOD; 0..3 = force all trees to LOD
    int  forceLod() const noexcept;

    // Render one complete frame into `targetFbo` (0 = default framebuffer).
    // When `syncStats` is true, GPU timer queries & indirect instance counts are read back synchronously.
    void renderFrame(const CameraState& camera,
                     int viewportWidth,
                     int viewportHeight,
                     float timeSec = 0.0f,
                     uint32_t targetFbo = 0,
                     bool syncStats = false);

    // Render one standard real-time frame into an internal offscreen RGBA8 FBO (bottom-up OpenGL pixel layout).
    bool renderSingleFrameRgba(const CameraState& camera,
                               int width,
                               int height,
                               std::vector<uint8_t>& outRgbaBottomUp,
                               float timeSec = 0.0f,
                               std::string* outError = nullptr);

    // Offline-quality multi-sample accumulation still render (returns top-down RGBA8 buffer).
    bool renderHighQualityStill(const CameraState& camera,
                                int width,
                                int height,
                                const HighQualityStillOptions& opts,
                                std::vector<uint8_t>& outRgbaTopDown,
                                float timeSec = 0.0f,
                                std::string* outError = nullptr,
                                std::function<bool(int, int)> progressCb = nullptr);

    bool saveHighQualityStillPng(const CameraState& camera,
                                 int width,
                                 int height,
                                 const HighQualityStillOptions& opts,
                                 const std::string& pngPath,
                                 float timeSec = 0.0f,
                                 std::string* outError = nullptr,
                                 std::function<bool(int, int)> progressCb = nullptr);

    const FrameStats& lastStats() const noexcept;
    const TerrainData& terrain() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Helper: evaluate Catmull-Rom spline camera path at time tSec.
CameraState evaluateCameraSpline(const std::vector<CameraKeyframe>& keyframes, float tSec);

}  // namespace forest3d
