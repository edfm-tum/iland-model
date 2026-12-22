/********************************************************************************************
**    iLand - an individual based forest landscape and disturbance model
**    https://iland-model.org
**    Copyright (C) 2009-  Werner Rammer, Rupert Seidl
**
**    This program is free software: you can redistribute it and/or modify
**    it under the terms of the GNU General Public License as published by
**    the Free Software Foundation, either version 3 of the License, or
**    (at your option) any later version.
**
**    This program is distributed in the hope that it will be useful,
**    but WITHOUT ANY WARRANTY; without even the implied warranty of
**    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**    GNU General Public License for more details.
**
**    You should have received a copy of the GNU General Public License
**    along with this program.  If not, see <http://www.gnu.org/licenses/>.
********************************************************************************************/

#ifndef FOREST3DBRIDGE_H
#define FOREST3DBRIDGE_H

#include "forest3d/PakLoader.h"
#include "forest3d/SceneData.h"
#include "forest3d/Types.h"

#include <QColor>
#include <QString>
#include <QVector>

#include <array>
#include <memory>

class Model;

// Exact, non-mirrored metric coordinate conversion between iLand (SW origin, +X East, +Y North)
// and forest3d OpenGL right-handed Y-up (+X East, +Y Up, -Z North / +Z South).
struct Forest3DCoordMapping {
    double originX     = 0.0;
    double originY     = 0.0;
    double worldWidth  = 0.0;
    double worldDepth  = 0.0;
    double modelWidth  = 0.0;
    double modelHeight = 0.0;

    bool isValid() const noexcept { return worldWidth > 0.0 && worldDepth > 0.0; }

    void ilandToForest3d(double ix, double iy, double iz, float &wx, float &wy, float &wz) const noexcept {
        wx = static_cast<float>(ix - originX);
        wy = static_cast<float>(iz);
        wz = static_cast<float>(worldDepth - (iy - originY));
    }

    void forest3dToIland(float wx, float wy, float wz, double &ix, double &iy, double &iz) const noexcept {
        ix = originX + static_cast<double>(wx);
        iy = originY + (worldDepth - static_cast<double>(wz));
        iz = static_cast<double>(wy);
    }
};

enum class Forest3DFilterMode {
    HideNonMatching   = 0,
    HighlightMatching = 1,
};

enum class Forest3DColorMode {
    Natural        = 0,
    SpeciesColor   = 1,
    ExpressionRamp = 2,
};

enum class Forest3DRampPalette {
    Viridis = 0,
    Turbo   = 1,
    YlGnBu  = 2,
    RdYlGn  = 3,
};

enum class Forest3DOverlayKind {
    None            = 0,
    StandGrid       = 1,
    DominantHeight  = 2,
    LightField      = 3,
    ElevationDem    = 4,
};

struct Forest3DBuildOptions {
    QString            treeFilterExpression;
    Forest3DFilterMode filterMode    = Forest3DFilterMode::HideNonMatching;
    bool               dimUnselected = true;

    QString            deadTreeFilterExpression;
    QString            saplingFilterExpression;

    Forest3DColorMode   colorMode      = Forest3DColorMode::Natural;
    QString             colorExpression;
    Forest3DRampPalette rampPalette    = Forest3DRampPalette::Viridis;
    bool                rampAutoRange  = true;
    double              rampMin        = 0.0;
    double              rampMax        = 100.0;
};

struct Forest3DSpeciesLegendEntry {
    QString                    ilandCode;
    QString                    ilandName;
    QColor                     displayColor;
    uint8_t                    tintSlot     = 0;
    uint16_t                   pakSpeciesId = 0;
    QString                    pakCode;
    QString                    pakName;
    forest3d::SpeciesMatchKind matchKind    = forest3d::SpeciesMatchKind::DefaultFallback;
};

struct Forest3DBuildStats {
    int     totalLivingTrees      = 0;
    int     renderedLivingTrees   = 0;
    int     matchedLivingTrees    = 0;
    int     standingSnags         = 0;
    int     lyingDeadwood         = 0;
    int     saplingCellsPopulated = 0;
    int     saplingCohortsPacked  = 0;
    int     totalSaplingCells     = 0;
    int     matchedSaplingCells   = 0;
    bool    saplingFilterApplied  = false;
    double  buildMs               = 0.0;
    double  computedRampMin       = 0.0;
    double  computedRampMax       = 1.0;
    QString filterError;
    QString colorExprError;
    QString deadFilterError;
    QString saplingFilterError;
};

struct Forest3DBuildResult {
    std::shared_ptr<forest3d::SceneData> scene;
    Forest3DCoordMapping                 mapping;
    std::array<uint32_t, 32>             tintPalette{};
    std::array<uint8_t, 64>              saplingSpeciesTintIds{};
    QVector<Forest3DSpeciesLegendEntry>  speciesLegend;
    Forest3DBuildStats                   stats;
};

// Stateful in-memory converter from live iLand Model* to forest3d::SceneData.
// Caches converted DEM terrain across simulation years for minimal update latency.
class Forest3DBridge {
public:
    Forest3DBridge() = default;

    void invalidateTerrainCache();

    // Ensure cached TerrainData and coordinate mapping are built for `model` (O(1) once cached).
    bool ensureTerrain(Model *model);

    // Compute default overview and close-up cameras centered on `model->extent()` using cached terrain.
    bool computeDefaultCameras(Model *model,
                               forest3d::CameraKeyframe &outOverview,
                               forest3d::CameraKeyframe &outCloseup) const;

    // Build complete SceneData (terrain, living trees, standing snags, lying deadwood, 2m saplings).
    // Note: grass / understory extraction is intentionally omitted until iLand's understory module lands.
    Forest3DBuildResult buildScene(Model *model,
                                   const forest3d::SpeciesMapper &mapper,
                                   const Forest3DBuildOptions &opts);

    // Build a geographically aligned 2D RGBA terrain overlay directly from live iLand grids.
    forest3d::OverlayImage buildOverlay(Model *model,
                                        Forest3DOverlayKind kind,
                                        float opacity) const;

    // Sample DEM elevation (m) at iLand metric coordinate (x, y) using the cached TerrainData.
    float sampleElevationAtIland(double ix, double iy) const;

    const Forest3DCoordMapping &lastMapping() const noexcept { return mCoordMapping; }
    const forest3d::TerrainData &cachedTerrain() const noexcept { return mCachedTerrain; }

    // Evaluate a color ramp at t in [0, 1] and pack as 0xRRGGBBAA.
    static uint32_t sampleRampRgba(Forest3DRampPalette palette, double t01);

private:
    const Model          *mCachedModel = nullptr;
    int                   mCachedDemSizeX = -1;
    int                   mCachedDemSizeY = -1;
    double                mCachedExtentW  = -1.0;
    double                mCachedExtentH  = -1.0;
    forest3d::TerrainData mCachedTerrain;
    Forest3DCoordMapping  mCoordMapping;
};

#endif // FOREST3DBRIDGE_H
