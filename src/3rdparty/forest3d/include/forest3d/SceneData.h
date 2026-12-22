#pragma once

// =============================================================================
// forest3d — Terrain, Landscape, PDB/PDBB & Scene Data Structures
// =============================================================================

#include "forest3d/PakLoader.h"
#include "forest3d/Types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace forest3d {

// -----------------------------------------------------------------------------
// Row-Major Heightfield Terrain Grid (X = East/col, Z = South/row, Y = Up)
// -----------------------------------------------------------------------------
struct TerrainData {
    int                width   = 0;       // Columns (X axis)
    int                height  = 0;       // Rows    (Z axis)
    float              cellSize = 1.0f;   // Meters per cell
    int64_t            originX = 0;       // Projected world origin X (m)
    int64_t            originY = 0;       // Projected world origin Y (m)
    float              minElev = 0.0f;
    float              maxElev = 0.0f;
    std::vector<float> elevations;        // Size = width * height, [row * width + col]

    bool  isValid() const noexcept { return width > 1 && height > 1 && elevations.size() == static_cast<size_t>(width) * height; }
    float worldWidth() const noexcept { return static_cast<float>(width > 0 ? width - 1 : 0) * cellSize; }
    float worldDepth() const noexcept { return static_cast<float>(height > 0 ? height - 1 : 0) * cellSize; }

    void  recomputeBounds();
    float sampleHeight(float wx, float wz) const noexcept;
    void  sampleNormal(float wx, float wz, float& nx, float& ny, float& nz) const noexcept;

    // Optional downsampling copy (if DEM exceeds maxDim on either axis)
    TerrainData downsampleToMaxDim(int maxDim) const;
};

// -----------------------------------------------------------------------------
// Optional 2D RGBA GIS Overlay (draped over terrain)
// -----------------------------------------------------------------------------
struct OverlayImage {
    int                  width = 0;
    int                  height = 0;
    float                opacity = 0.0f;
    std::vector<uint8_t> rgba;  // width * height * 4
};

// -----------------------------------------------------------------------------
// World-Space Tree Input (before 500 m tile quantization)
// -----------------------------------------------------------------------------
struct WorldTreeEntry {
    float    x = 0.0f;
    float    y = 0.0f;
    float    z = 0.0f;
    float    height = 10.0f;
    float    radius = 2.0f;
    uint16_t model_id = 0;
    uint8_t  yaw_u8 = 0;
    uint8_t  aux_u8 = 0;
    uint16_t flags = 0;
};

// -----------------------------------------------------------------------------
// EcoViz .pdb / .pdbb Parsed Records
// -----------------------------------------------------------------------------
struct PdbTreeRecord {
    int32_t  treeId = 0;
    char     speciesCode[8]{};
    float    x = 0.0f;
    float    y = 0.0f;
    float    height = 0.0f;
    float    radius = 0.0f;
    float    dbh = 0.0f;
    int32_t  status = 0;  // 0 = alive, 1 = dead standing
};

struct PdbCohortRecord {
    float    xs = 0.0f;
    float    ys = 0.0f;
    char     speciesCode[8]{};
    float    dbh = 0.0f;
    float    height = 0.0f;
    float    nplants = 0.0f;
};

struct PdbDataset {
    std::string                  version;
    int64_t                      originX = 0;
    int64_t                      originY = 0;
    int32_t                      timestep = 0;
    std::vector<PdbTreeRecord>   trees;
    std::vector<PdbCohortRecord> cohorts;
};

// -----------------------------------------------------------------------------
// 2x2 m Understory & Sapling Grid Containers
// -----------------------------------------------------------------------------
struct UnderstoryGridData {
    int                             width = 0;
    int                             height = 0;
    float                           cellSize = 2.0f;
    std::vector<UnderstoryCell>     cells;
    std::vector<UnderstoryPftEntry> pftTable;  // Optional runtime PFT overrides (1-based index = idx + 1)

    bool isValid() const noexcept { return width > 0 && height > 0 && cells.size() == static_cast<size_t>(width) * height; }
};

struct SaplingGridData {
    int                         width = 0;
    int                         height = 0;
    float                       cellSize = 2.0f;
    std::vector<SaplingCellGPU> cells;

    bool isValid() const noexcept { return width > 0 && height > 0 && cells.size() == static_cast<size_t>(width) * height; }
};

// -----------------------------------------------------------------------------
// Complete Scene Package (passed to ForestRenderer or built by viewer)
// -----------------------------------------------------------------------------
struct SceneData {
    std::string                 name;
    TerrainData                 terrain;
    OverlayImage                overlay;
    std::vector<TreeTileHeader> tiles;
    std::vector<TreeInstance>   instances;
    UnderstoryGridData          understory;
    SaplingGridData             saplings;
    CameraKeyframe              defaultCamera;
    CameraKeyframe              closeupCamera;
    std::vector<CameraKeyframe> flythroughPath;
    RenderSettings              defaultSettings;
    bool                        hasFixedForceLod = false;
    int                         forceLod = -1;
};

// -----------------------------------------------------------------------------
// File Loaders & Tiling Helpers
// -----------------------------------------------------------------------------
bool loadElv(const std::string& path, TerrainData& outTerrain, std::string* outError = nullptr);
bool loadElvBinary(const std::string& path, TerrainData& outTerrain, std::string* outError = nullptr);
bool loadElevationFile(const std::string& path, TerrainData& outTerrain, std::string* outError = nullptr);

bool loadPdb(const std::string& path, PdbDataset& outPdb, std::string* outError = nullptr);
bool loadPdbBinary(const std::string& path, PdbDataset& outPdb, std::string* outError = nullptr);
bool loadPdbFile(const std::string& path, PdbDataset& outPdb, std::string* outError = nullptr);

// Pack arbitrary world-space tree/snag/log entries into tileSizeM x tileSizeM spatial tiles.
void tileWorldInstances(const std::vector<WorldTreeEntry>& entries,
                        float tileSizeM,
                        std::vector<TreeTileHeader>& outTiles,
                        std::vector<TreeInstance>& outInstances);

// Convert an EcoViz PdbDataset + TerrainData into tiled GPU instances + 2 m sapling grid.
void buildInstancesFromPdb(const PdbDataset& pdb,
                           const TerrainData& terrain,
                           const SpeciesMapper& mapper,
                           std::vector<TreeTileHeader>& outTiles,
                           std::vector<TreeInstance>& outInstances,
                           SaplingGridData& outSaplings,
                           std::string* outWarning = nullptr,
                           float* outAnchorX = nullptr,
                           float* outAnchorZ = nullptr);

}  // namespace forest3d
