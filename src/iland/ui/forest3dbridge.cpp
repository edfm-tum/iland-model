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

#include "forest3dbridge.h"

#include "deadtree.h"
#include "dem.h"
#include "exception.h"
#include "expression.h"
#include "expressionwrapper.h"
#include "globalsettings.h"
#include "mapgrid.h"
#include "model.h"
#include "resourceunit.h"
#include "resourceunitspecies.h"
#include "saplings.h"
#include "snag.h"
#include "species.h"
#include "speciesset.h"
#include "tree.h"
#include "understory.h"
#include "understorypft.h"
#include "understoryplant.h"

#include <QElapsedTimer>
#include <QJSEngine>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace {

inline uint32_t hashU32(uint32_t x) noexcept {
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

struct RgbStop {
    float r, g, b;
};

uint32_t sampleStops(const RgbStop *stops, int count, double t01) noexcept {
    const double t = std::clamp(t01, 0.0, 1.0);
    const double scaled = t * static_cast<double>(count - 1);
    const int i0 = std::clamp(static_cast<int>(std::floor(scaled)), 0, count - 1);
    const int i1 = std::min(i0 + 1, count - 1);
    const float f = static_cast<float>(scaled - static_cast<double>(i0));
    const float r = stops[i0].r + (stops[i1].r - stops[i0].r) * f;
    const float g = stops[i0].g + (stops[i1].g - stops[i0].g) * f;
    const float b = stops[i0].b + (stops[i1].b - stops[i0].b) * f;
    return forest3d::packTintRgba(
        static_cast<uint8_t>(std::clamp(std::lround(r * 255.0f), 0l, 255l)),
        static_cast<uint8_t>(std::clamp(std::lround(g * 255.0f), 0l, 255l)),
        static_cast<uint8_t>(std::clamp(std::lround(b * 255.0f), 0l, 255l)),
        255u);
}

forest3d::DeathReason mapDeathReason(int ilandReason) noexcept {
    switch (ilandReason) {
    case 1: return forest3d::DeathReason::Normal;
    case 2: return forest3d::DeathReason::BarkBeetle;
    case 3: return forest3d::DeathReason::Wind;
    case 4: return forest3d::DeathReason::Fire;
    case 5: return forest3d::DeathReason::Management;
    default: return forest3d::DeathReason::Normal;
    }
}

void unpackRgba8(uint32_t packed, uint8_t &r, uint8_t &g, uint8_t &b, uint8_t &a) noexcept {
    r = static_cast<uint8_t>((packed >> 24u) & 0xFFu);
    g = static_cast<uint8_t>((packed >> 16u) & 0xFFu);
    b = static_cast<uint8_t>((packed >> 8u)  & 0xFFu);
    a = static_cast<uint8_t>( packed         & 0xFFu);
}

// Fill invalid (-1 / non-finite) DEM cells using O(N) multi-source BFS from valid cells
// so irregular landscape boundaries stay smooth instead of dropping to cliff walls.
void fillInvalidDemCells(std::vector<float> &cells, int nx, int ny) {
    const size_t total = static_cast<size_t>(nx) * static_cast<size_t>(ny);
    std::vector<uint8_t> valid(total, 0u);
    std::queue<int> q;
    int validCount = 0;

    for (size_t i = 0; i < total; ++i) {
        const float v = cells[i];
        if (std::isfinite(v) && v > -0.5f) {
            valid[i] = 1u;
            ++validCount;
        }
    }

    if (validCount == 0) {
        std::fill(cells.begin(), cells.end(), 0.0f);
        return;
    }
    if (validCount == static_cast<int>(total)) {
        return;
    }

    const int dx[4] = {-1, 1, 0, 0};
    const int dy[4] = {0, 0, -1, 1};

    // Seed BFS with valid cells bordering at least one invalid cell
    for (int y = 0; y < ny; ++y) {
        for (int x = 0; x < nx; ++x) {
            const int idx = y * nx + x;
            if (!valid[idx]) continue;
            bool touchesInvalid = false;
            for (int d = 0; d < 4; ++d) {
                const int nx2 = x + dx[d];
                const int ny2 = y + dy[d];
                if (nx2 >= 0 && nx2 < nx && ny2 >= 0 && ny2 < ny && !valid[ny2 * nx + nx2]) {
                    touchesInvalid = true;
                    break;
                }
            }
            if (touchesInvalid) q.push(idx);
        }
    }

    while (!q.empty()) {
        const int cur = q.front();
        q.pop();
        const int cx = cur % nx;
        const int cy = cur / nx;
        const float val = cells[cur];
        for (int d = 0; d < 4; ++d) {
            const int nx2 = cx + dx[d];
            const int ny2 = cy + dy[d];
            if (nx2 < 0 || nx2 >= nx || ny2 < 0 || ny2 >= ny) continue;
            const int nidx = ny2 * nx + nx2;
            if (!valid[nidx]) {
                cells[nidx] = val;
                valid[nidx] = 1u;
                q.push(nidx);
            }
        }
    }
}

struct SpeciesLookupEntry {
    uint16_t pakSpeciesId = 0;
    uint8_t  tintSlot     = 0;
    bool     valid        = false;
};

uint8_t resolveBaseUnderstoryPakPftId(const UnderstoryPFT *pft) noexcept {
    if (!pft) return 1u;
    const QString vis = pft->visualType().trimmed().toLower();
    if (!vis.isEmpty()) {
        if (vis == QLatin1String("grass") || vis == QLatin1String("gram") ||
            vis == QLatin1String("graminoid") || vis == QLatin1String("graminoids")) {
            return 1u;
        }
        if (vis == QLatin1String("sedge") || vis == QLatin1String("rush") || vis == QLatin1String("carex")) {
            return 2u;
        }
        if (vis == QLatin1String("forb") || vis == QLatin1String("forbs") ||
            vis == QLatin1String("herb") || vis == QLatin1String("herbs")) {
            return 3u;
        }
        if (vis == QLatin1String("fern") || vis == QLatin1String("ferns") || vis == QLatin1String("bracken")) {
            return 4u;
        }
        if (vis == QLatin1String("dwarf_shrub") || vis == QLatin1String("dwarfshrub") ||
            vis == QLatin1String("sshr") || vis == QLatin1String("short_shrub") ||
            vis == QLatin1String("shortshrub") || vis == QLatin1String("heath") ||
            vis == QLatin1String("bilberry")) {
            return 5u;
        }
        if (vis == QLatin1String("shrub") || vis == QLatin1String("shrubs") ||
            vis == QLatin1String("tshr") || vis == QLatin1String("tall_shrub") ||
            vis == QLatin1String("tallshrub") || vis == QLatin1String("bush") ||
            vis == QLatin1String("bushes")) {
            return 6u;
        }
    }

    const QString name = pft->name().trimmed().toLower();
    if (name.startsWith(QLatin1String("tshr")) || name.contains(QLatin1String("tall_shrub")) ||
        name.contains(QLatin1String("tallshrub")) || name.contains(QLatin1String("bush"))) {
        return 6u;
    }
    if (name.startsWith(QLatin1String("sshr")) || name.contains(QLatin1String("dwarf")) ||
        name.contains(QLatin1String("short_shrub")) || name.contains(QLatin1String("shortshrub")) ||
        name.contains(QLatin1String("heath")) || name.contains(QLatin1String("vacc"))) {
        return 5u;
    }
    if (name.contains(QLatin1String("shrub"))) return 6u;
    if (name.contains(QLatin1String("fern")) || name.contains(QLatin1String("pter")) ||
        name.contains(QLatin1String("dryo"))) {
        return 4u;
    }
    if (name.contains(QLatin1String("sedge")) || name.contains(QLatin1String("carex"))) return 2u;
    if (name.startsWith(QLatin1String("gram")) || name.contains(QLatin1String("grass"))) return 1u;
    if (name.startsWith(QLatin1String("forb")) || name.contains(QLatin1String("herb"))) return 3u;
    return 1u;
}

bool parseOptionalPftColor(const QString &raw, uint8_t outRgba[4]) {
    const QString t = raw.trimmed();
    if (t.isEmpty() || t.compare(QLatin1String("na"), Qt::CaseInsensitive) == 0 ||
        t.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0) {
        return false;
    }
    QColor c = QColor::fromString(t);
    if (!c.isValid() && t.size() == 6) {
        c = QColor::fromString(QLatin1Char('#') + t);
    }
    if (!c.isValid()) return false;
    outRgba[0] = static_cast<uint8_t>(c.red());
    outRgba[1] = static_cast<uint8_t>(c.green());
    outRgba[2] = static_cast<uint8_t>(c.blue());
    outRgba[3] = 255u;
    return true;
}

} // namespace

uint32_t Forest3DBridge::sampleRampRgba(Forest3DRampPalette palette, double t01) {
    static constexpr RgbStop kViridis[] = {
        {0.267f, 0.005f, 0.329f},
        {0.283f, 0.141f, 0.458f},
        {0.254f, 0.265f, 0.530f},
        {0.207f, 0.372f, 0.553f},
        {0.164f, 0.471f, 0.558f},
        {0.128f, 0.567f, 0.551f},
        {0.135f, 0.659f, 0.518f},
        {0.267f, 0.749f, 0.441f},
        {0.478f, 0.821f, 0.318f},
        {0.741f, 0.873f, 0.150f},
        {0.993f, 0.906f, 0.144f},
    };
    static constexpr RgbStop kTurbo[] = {
        {0.190f, 0.072f, 0.232f},
        {0.276f, 0.351f, 0.800f},
        {0.171f, 0.618f, 0.896f},
        {0.156f, 0.805f, 0.659f},
        {0.479f, 0.916f, 0.358f},
        {0.810f, 0.869f, 0.184f},
        {0.985f, 0.642f, 0.193f},
        {0.927f, 0.319f, 0.088f},
        {0.480f, 0.016f, 0.011f},
    };
    static constexpr RgbStop kYlGnBu[] = {
        {1.000f, 1.000f, 0.851f},
        {0.929f, 0.973f, 0.694f},
        {0.780f, 0.914f, 0.706f},
        {0.498f, 0.804f, 0.733f},
        {0.255f, 0.714f, 0.769f},
        {0.114f, 0.569f, 0.753f},
        {0.133f, 0.369f, 0.659f},
        {0.145f, 0.204f, 0.580f},
        {0.031f, 0.114f, 0.345f},
    };
    static constexpr RgbStop kRdYlGn[] = {
        {0.647f, 0.000f, 0.149f},
        {0.843f, 0.188f, 0.153f},
        {0.957f, 0.427f, 0.263f},
        {0.992f, 0.682f, 0.380f},
        {0.996f, 0.878f, 0.545f},
        {1.000f, 1.000f, 0.749f},
        {0.851f, 0.937f, 0.545f},
        {0.651f, 0.851f, 0.416f},
        {0.400f, 0.741f, 0.388f},
        {0.102f, 0.596f, 0.314f},
        {0.000f, 0.408f, 0.216f},
    };

    switch (palette) {
    case Forest3DRampPalette::Viridis: return sampleStops(kViridis, 11, t01);
    case Forest3DRampPalette::Turbo:   return sampleStops(kTurbo,    9, t01);
    case Forest3DRampPalette::YlGnBu:  return sampleStops(kYlGnBu,   9, t01);
    case Forest3DRampPalette::RdYlGn:  return sampleStops(kRdYlGn,  11, t01);
    }
    return sampleStops(kViridis, 11, t01);
}

void Forest3DBridge::invalidateTerrainCache() {
    mCachedModel = nullptr;
    mCachedDemSizeX = -1;
    mCachedDemSizeY = -1;
    mCachedExtentW = -1.0;
    mCachedExtentH = -1.0;
    mCachedTerrain = forest3d::TerrainData{};
    mCoordMapping = Forest3DCoordMapping{};
}

bool Forest3DBridge::ensureTerrain(Model *model) {
    if (!model || !model->isSetup()) return false;

    const DEM *dem = model->dem();
    const bool hasDem = (dem != nullptr && !dem->isEmpty() && dem->sizeX() > 0 && dem->sizeY() > 0);
    const int demX = hasDem ? dem->sizeX() : 0;
    const int demY = hasDem ? dem->sizeY() : 0;
    const QRectF ext = model->extent();

    if (mCachedModel == model &&
        mCachedTerrain.isValid() &&
        mCachedDemSizeX == demX &&
        mCachedDemSizeY == demY &&
        std::fabs(mCachedExtentW - ext.width()) < 1e-3 &&
        std::fabs(mCachedExtentH - ext.height()) < 1e-3) {
        return true;
    }

    forest3d::TerrainData terrain{};
    Forest3DCoordMapping mapping{};
    mapping.modelWidth = ext.width();
    mapping.modelHeight = ext.height();

    if (hasDem) {
        const QRectF rect = dem->metricRect();
        const float cs = (dem->cellsize() > 0.0f) ? dem->cellsize() : 10.0f;
        const int nx = dem->sizeX();
        const int ny = dem->sizeY();

        std::vector<float> demCells(static_cast<size_t>(nx) * static_cast<size_t>(ny));
        for (int iy = 0; iy < ny; ++iy) {
            for (int ix = 0; ix < nx; ++ix) {
                demCells[static_cast<size_t>(iy) * static_cast<size_t>(nx) + static_cast<size_t>(ix)] =
                    dem->constValueAtIndex(ix, iy);
            }
        }
        fillInvalidDemCells(demCells, nx, ny);

        // Build (nx+1) x (ny+1) heightfield covering exact metricRect() [left, right] x [top, bottom].
        // Row 0 = North (max iLand Y), Row ny = South (min iLand Y).
        terrain.width = nx + 1;
        terrain.height = ny + 1;
        terrain.cellSize = cs;
        terrain.originX = static_cast<int64_t>(std::llround(rect.left()));
        terrain.originY = static_cast<int64_t>(std::llround(rect.top()));
        terrain.elevations.resize(static_cast<size_t>(terrain.width) * static_cast<size_t>(terrain.height));

        for (int row = 0; row <= ny; ++row) {
            const int iyBase = ny - row; // Corner y index in DEM cell coordinates
            const int cy0 = std::clamp(iyBase - 1, 0, ny - 1);
            const int cy1 = std::clamp(iyBase, 0, ny - 1);
            for (int col = 0; col <= nx; ++col) {
                const int cx0 = std::clamp(col - 1, 0, nx - 1);
                const int cx1 = std::clamp(col, 0, nx - 1);
                const float h00 = demCells[static_cast<size_t>(cy0) * nx + cx0];
                const float h10 = demCells[static_cast<size_t>(cy0) * nx + cx1];
                const float h01 = demCells[static_cast<size_t>(cy1) * nx + cx0];
                const float h11 = demCells[static_cast<size_t>(cy1) * nx + cx1];
                terrain.elevations[static_cast<size_t>(row) * terrain.width + col] =
                    0.25f * (h00 + h10 + h01 + h11);
            }
        }
        terrain.recomputeBounds();

        mapping.originX = rect.left();
        mapping.originY = rect.top();
        mapping.worldWidth = terrain.worldWidth();
        mapping.worldDepth = terrain.worldDepth();
    } else {
        // Synthesize flat 10 m terrain at 0.0 m over model extent
        const float cs = 10.0f;
        const double w = std::max(ext.width(), 100.0);
        const double h = std::max(ext.height(), 100.0);
        const int nx = std::max(2, static_cast<int>(std::ceil(w / cs)));
        const int ny = std::max(2, static_cast<int>(std::ceil(h / cs)));

        terrain.width = nx + 1;
        terrain.height = ny + 1;
        terrain.cellSize = cs;
        terrain.originX = static_cast<int64_t>(std::llround(ext.left()));
        terrain.originY = static_cast<int64_t>(std::llround(ext.top()));
        terrain.elevations.assign(static_cast<size_t>(terrain.width) * static_cast<size_t>(terrain.height), 0.0f);
        terrain.minElev = 0.0f;
        terrain.maxElev = 0.0f;

        mapping.originX = ext.left();
        mapping.originY = ext.top();
        mapping.worldWidth = terrain.worldWidth();
        mapping.worldDepth = terrain.worldDepth();
    }

    mCachedModel = model;
    mCachedDemSizeX = demX;
    mCachedDemSizeY = demY;
    mCachedExtentW = ext.width();
    mCachedExtentH = ext.height();
    mCachedTerrain = std::move(terrain);
    mCoordMapping = mapping;
    return mCachedTerrain.isValid();
}

float Forest3DBridge::sampleElevationAtIland(double ix, double iy) const {
    if (!mCachedTerrain.isValid() || !mCoordMapping.isValid()) return 0.0f;
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
    mCoordMapping.ilandToForest3d(ix, iy, 0.0, wx, wy, wz);
    return mCachedTerrain.sampleHeight(wx, wz);
}

bool Forest3DBridge::computeDefaultCameras(Model *model,
                                           forest3d::CameraKeyframe &outOverview,
                                           forest3d::CameraKeyframe &outCloseup) const {
    if (!model || !model->isSetup() || !mCachedTerrain.isValid() || !mCoordMapping.isValid()) {
        return false;
    }
    const double cxIland = model->extent().center().x();
    const double cyIland = model->extent().center().y();
    float cx = 0.0f, cy = 0.0f, cz = 0.0f;
    mCoordMapping.ilandToForest3d(cxIland, cyIland, 0.0, cx, cy, cz);
    const float groundH = mCachedTerrain.sampleHeight(cx, cz);
    const float diag = static_cast<float>(std::hypot(model->extent().width(), model->extent().height()));
    const float overviewDist = std::clamp(diag * 0.72f, 120.0f, 15000.0f);

    outOverview = forest3d::CameraKeyframe{};
    outOverview.pos[0] = cx + overviewDist * 0.50f;
    outOverview.pos[1] = groundH + std::max(overviewDist * 0.42f, 65.0f);
    outOverview.pos[2] = cz + overviewDist * 0.72f;
    outOverview.target[0] = cx;
    outOverview.target[1] = groundH + 15.0f;
    outOverview.target[2] = cz;
    outOverview.fov_deg = 48.0f;

    const float closeDist = std::clamp(diag * 0.18f, 45.0f, 220.0f);
    outCloseup = forest3d::CameraKeyframe{};
    outCloseup.pos[0] = cx + closeDist * 0.55f;
    outCloseup.pos[1] = groundH + std::max(closeDist * 0.30f, 24.0f);
    outCloseup.pos[2] = cz + closeDist * 0.78f;
    outCloseup.target[0] = cx;
    outCloseup.target[1] = groundH + 14.0f;
    outCloseup.target[2] = cz;
    outCloseup.fov_deg = 45.0f;
    return true;
}

Forest3DBuildResult Forest3DBridge::buildScene(Model *model,
                                               const forest3d::SpeciesMapper &mapper,
                                               const Forest3DBuildOptions &opts) {
    QElapsedTimer timer;
    timer.start();

    Forest3DBuildResult result{};
    result.tintPalette.fill(0u);
    result.saplingSpeciesTintIds.fill(0u);

    if (!model || !model->isSetup() || !ensureTerrain(model)) {
        return result;
    }

    auto scene = std::make_shared<forest3d::SceneData>();
    scene->name = "iLand Live Landscape";
    scene->terrain = mCachedTerrain;
    result.mapping = mCoordMapping;

    // -------------------------------------------------------------------------
    // 1. Build O(1) per-species lookup table + species tint palette & legend
    // -------------------------------------------------------------------------
    std::vector<SpeciesLookupEntry> spTable;
    SpeciesSet *spSet = model->speciesSet();
    const QList<ResourceUnit *> &ruList = model->ruList();
    if (spSet) {
        const QList<Species *> activeSpecies = spSet->activeSpecies();
        int maxIdx = 0;
        for (const Species *sp : activeSpecies) {
            if (sp && sp->index() > maxIdx) maxIdx = sp->index();
        }
        spTable.resize(static_cast<size_t>(maxIdx + 1));

        // Assign the 31 available GPU palette slots without ever overwriting an already-assigned slot.
        // When a project has > 31 active species (e.g. full 32-species European DB), prioritize species
        // that actually have stems in the landscape and map overflow species to the nearest palette color.
        std::vector<int> slotOrder;
        slotOrder.reserve(static_cast<size_t>(activeSpecies.size()));
        for (int i = 0; i < activeSpecies.size(); ++i) {
            if (activeSpecies[i] && activeSpecies[i]->index() >= 0) {
                slotOrder.push_back(i);
            }
        }
        if (slotOrder.size() > 31u) {
            std::vector<uint64_t> spCounts(static_cast<size_t>(maxIdx + 1), 0u);
            for (const ResourceUnit *ru : ruList) {
                if (!ru) continue;
                for (const Tree &t : ru->constTrees()) {
                    if (!t.isDead() && t.species() && t.species()->index() >= 0 &&
                        static_cast<size_t>(t.species()->index()) < spCounts.size()) {
                        ++spCounts[static_cast<size_t>(t.species()->index())];
                    }
                }
                if (Snag *snag = ru->snag()) {
                    for (const DeadTree &dt : snag->deadTrees()) {
                        if (dt.species() && dt.species()->index() >= 0 &&
                            static_cast<size_t>(dt.species()->index()) < spCounts.size()) {
                            ++spCounts[static_cast<size_t>(dt.species()->index())];
                        }
                    }
                }
            }
            std::stable_sort(slotOrder.begin(), slotOrder.end(), [&](int a, int b) {
                const uint64_t ca = spCounts[static_cast<size_t>(activeSpecies[a]->index())];
                const uint64_t cb = spCounts[static_cast<size_t>(activeSpecies[b]->index())];
                return ca > cb;
            });
        }

        std::array<QColor, 32> assignedColors{};
        uint8_t assignedCount = 0u;
        std::vector<uint8_t> spAssignedSlot(static_cast<size_t>(activeSpecies.size()), 0u);
        for (int pos : slotOrder) {
            const Species *sp = activeSpecies[pos];
            const QColor col = sp->displayColor();
            uint8_t slot = 0u;
            if (assignedCount < 31u) {
                ++assignedCount;
                slot = assignedCount;
                assignedColors[slot] = col;
                if (opts.colorMode == Forest3DColorMode::SpeciesColor) {
                    result.tintPalette[slot] = forest3d::packTintRgba(
                        static_cast<uint8_t>(col.red()),
                        static_cast<uint8_t>(col.green()),
                        static_cast<uint8_t>(col.blue()),
                        255u);
                }
            } else {
                // Overflow (> 31 species): match closest existing palette slot without clobbering it
                int bestDist = std::numeric_limits<int>::max();
                slot = 1u;
                for (uint8_t s = 1u; s <= assignedCount; ++s) {
                    const int dr = col.red() - assignedColors[s].red();
                    const int dg = col.green() - assignedColors[s].green();
                    const int db = col.blue() - assignedColors[s].blue();
                    const int d2 = dr * dr + dg * dg + db * db;
                    if (d2 < bestDist) {
                        bestDist = d2;
                        slot = s;
                    }
                }
            }
            spAssignedSlot[static_cast<size_t>(pos)] = slot;
        }

        for (int i = 0; i < activeSpecies.size(); ++i) {
            const Species *sp = activeSpecies[i];
            if (!sp || sp->index() < 0) continue;
            const std::string code = sp->id().toStdString();
            const forest3d::SpeciesResolution res = mapper.resolveSpeciesDetailed(code);
            const uint8_t slot = spAssignedSlot[static_cast<size_t>(i)];

            SpeciesLookupEntry entry{};
            entry.pakSpeciesId = res.speciesId;
            entry.tintSlot = slot;
            entry.valid = true;
            spTable[static_cast<size_t>(sp->index())] = entry;

            const QColor col = sp->displayColor();
            if (opts.colorMode == Forest3DColorMode::SpeciesColor) {
                if (res.speciesId < result.saplingSpeciesTintIds.size()) {
                    // Prefer direct-matching species color when multiple iLand species share a pak species
                    if (result.saplingSpeciesTintIds[res.speciesId] == 0u ||
                        res.matchKind == forest3d::SpeciesMatchKind::Direct) {
                        result.saplingSpeciesTintIds[res.speciesId] = slot;
                    }
                }
            }

            Forest3DSpeciesLegendEntry leg{};
            leg.ilandCode = sp->id();
            leg.ilandName = sp->name();
            leg.displayColor = col;
            leg.tintSlot = slot;
            leg.pakSpeciesId = res.speciesId;
            leg.pakCode = QString::fromStdString(res.pakCode);
            leg.pakName = QString::fromStdString(res.pakName);
            leg.matchKind = res.matchKind;
            result.speciesLegend.push_back(std::move(leg));
        }
    }

    if (opts.colorMode == Forest3DColorMode::ExpressionRamp) {
        for (int s = 1; s <= 31; ++s) {
            const double t = static_cast<double>(s - 1) / 30.0;
            result.tintPalette[static_cast<size_t>(s)] = sampleRampRgba(opts.rampPalette, t);
        }
    }

    // -------------------------------------------------------------------------
    // 2. Compile optional Tree / DeadTree / Sapling Expressions
    // -------------------------------------------------------------------------
    auto tryCompileExpression = [](Expression &expr,
                                   ExpressionWrapper &wrapper,
                                   const QString &text,
                                   QString &errorOut) -> bool {
        const QString trimmed = text.trimmed();
        if (trimmed.isEmpty()) return false;

        QJSEngine *jsEngine = GlobalSettings::instance() ? GlobalSettings::instance()->scriptEngine() : nullptr;
        const bool hadJsErrorBefore = jsEngine && jsEngine->hasError();
        try {
            expr.setExpression(trimmed);
            expr.setModelObject(&wrapper);
            expr.setStrict(true);
            expr.setCatchExceptions(false);
            expr.parse(&wrapper);
            if (!expr.lastError().isEmpty()) {
                errorOut = expr.lastError();
                // Expression::parse() routes errors to QJSEngine::throwError() when an enclosing
                // ExprExceptionAsScriptError guard is active (e.g. during onAfterCreate/onYearEnd).
                // Clear that pending JS exception so a non-fatal visual filter/color expression
                // error degrades gracefully instead of aborting the simulation script.
                if (!hadJsErrorBefore && jsEngine && jsEngine->hasError()) {
                    jsEngine->catchError();
                }
                return false;
            }
            return true;
        } catch (const IException &e) {
            errorOut = e.message();
            return false;
        }
    };

    TreeWrapper treeWrapper;
    Expression treeFilterExpr;
    bool hasTreeFilter = tryCompileExpression(treeFilterExpr, treeWrapper, opts.treeFilterExpression, result.stats.filterError);

    Expression colorExpr;
    bool hasColorExpr = false;
    if (opts.colorMode == Forest3DColorMode::ExpressionRamp) {
        hasColorExpr = tryCompileExpression(colorExpr, treeWrapper, opts.colorExpression, result.stats.colorExprError);
    }

    DeadTreeWrapper deadWrapper;
    Expression deadFilterExpr;
    bool hasDeadFilter = tryCompileExpression(deadFilterExpr, deadWrapper, opts.deadTreeFilterExpression, result.stats.deadFilterError);
    if (!hasDeadFilter &&
        opts.deadTreeFilterExpression.trimmed().isEmpty() &&
        !opts.treeFilterExpression.trimmed().isEmpty() &&
        opts.filterMode == Forest3DFilterMode::HideNonMatching) {
        QString ignoredErr;
        hasDeadFilter = tryCompileExpression(deadFilterExpr, deadWrapper, opts.treeFilterExpression, ignoredErr);
    }

    SaplingWrapper sapWrapper;
    Expression sapFilterExpr;
    bool hasSapFilter = tryCompileExpression(sapFilterExpr, sapWrapper, opts.saplingFilterExpression, result.stats.saplingFilterError);
    if (hasSapFilter) {
        result.stats.saplingFilterApplied = true;
    } else if (opts.saplingFilterExpression.trimmed().isEmpty() &&
               !opts.treeFilterExpression.trimmed().isEmpty() &&
               opts.filterMode == Forest3DFilterMode::HideNonMatching) {
        QString ignoredErr;
        if (tryCompileExpression(sapFilterExpr, sapWrapper, opts.treeFilterExpression, ignoredErr)) {
            hasSapFilter = true;
            result.stats.saplingFilterApplied = true;
        }
    }

    // -------------------------------------------------------------------------
    // 3. Extract Living Trees, Standing Snags, and Lying Deadwood
    // -------------------------------------------------------------------------
    size_t estTrees = 0;
    for (const ResourceUnit *ru : ruList) {
        if (!ru) continue;
        estTrees += static_cast<size_t>(ru->constTrees().size());
        if (ru->snag()) estTrees += static_cast<size_t>(ru->snag()->deadTrees().size());
    }

    std::vector<forest3d::WorldTreeEntry> entries;
    entries.reserve(estTrees);

    struct RampSample {
        size_t entryIdx;
        double value;
    };
    std::vector<RampSample> rampSamples;
    if (hasColorExpr) {
        rampSamples.reserve(estTrees);
    }

    for (const ResourceUnit *ru : ruList) {
        if (!ru) continue;

        // 3a. Living trees
        const QVector<Tree> &trees = ru->constTrees();
        for (int i = 0; i < trees.size(); ++i) {
            const Tree &tree = trees[i];
            if (tree.isDead()) continue;
            const Species *sp = tree.species();
            if (!sp) continue;

            ++result.stats.totalLivingTrees;

            bool matched = true;
            if (hasTreeFilter) {
                treeWrapper.setTree(&tree);
                try {
                    matched = treeFilterExpr.executeBool();
                } catch (const IException &e) {
                    if (result.stats.filterError.isEmpty()) result.stats.filterError = e.message();
                    hasTreeFilter = false;
                    matched = true;
                }
            }
            if (matched) ++result.stats.matchedLivingTrees;
            if (hasTreeFilter && opts.filterMode == Forest3DFilterMode::HideNonMatching && !matched) {
                continue;
            }

            const int spIdx = sp->index();
            uint16_t pakSpId = 0;
            uint8_t spTintSlot = 0;
            if (spIdx >= 0 && static_cast<size_t>(spIdx) < spTable.size() && spTable[static_cast<size_t>(spIdx)].valid) {
                pakSpId = spTable[static_cast<size_t>(spIdx)].pakSpeciesId;
                spTintSlot = spTable[static_cast<size_t>(spIdx)].tintSlot;
            } else {
                pakSpId = mapper.resolveSpeciesId(sp->id().toStdString());
            }

            const QPointF pos = tree.position();
            float wx = 0.0f, wy = 0.0f, wz = 0.0f;
            mCoordMapping.ilandToForest3d(pos.x(), pos.y(), 0.0, wx, wy, wz);
            if (wx < 0.0f || wz < 0.0f || wx > mCachedTerrain.worldWidth() || wz > mCachedTerrain.worldDepth()) {
                continue;
            }
            wy = mCachedTerrain.sampleHeight(wx, wz) - 0.10f;

            const float h = std::max(tree.height(), 0.5f);
            float cr = tree.crownRadius();
            if (!std::isfinite(cr) || cr <= 0.05f) cr = std::max(0.6f, h * 0.14f);
            constexpr float kOpenCanopyDominanceThreshold = 0.65f;
            const bool openCanopy = (tree.dominance() > kOpenCanopyDominanceThreshold);
            const uint16_t modelId = mapper.selectLivingPrototype(pakSpId, h, cr, openCanopy);

            const uint32_t hsh = hashU32(static_cast<uint32_t>(tree.id()) ^ 0x9E3779B9u);
            const uint8_t yawU8 = static_cast<uint8_t>(hsh & 0xFFu);
            const uint8_t auxU8 = static_cast<uint8_t>((hsh >> 8u) & 0xFFu);

            const bool selected = hasTreeFilter && (opts.filterMode == Forest3DFilterMode::HighlightMatching) && matched;
            const uint8_t tintId = (opts.colorMode == Forest3DColorMode::SpeciesColor) ? spTintSlot : 0u;

            forest3d::WorldTreeEntry e{};
            e.x = wx;
            e.y = wy;
            e.z = wz;
            e.height = h;
            e.radius = cr;
            e.model_id = modelId;
            e.yaw_u8 = yawU8;
            e.aux_u8 = auxU8;
            e.flags = forest3d::packTreeFlags(
                forest3d::LifeState::Alive,
                0u,
                forest3d::DeathReason::None,
                false,
                false,
                selected,
                tintId);

            const size_t entryIdx = entries.size();
            entries.push_back(e);
            ++result.stats.renderedLivingTrees;

            if (hasColorExpr) {
                treeWrapper.setTree(&tree);
                try {
                    const double val = colorExpr.execute();
                    if (std::isfinite(val)) {
                        rampSamples.push_back({entryIdx, val});
                    }
                } catch (const IException &eEx) {
                    if (result.stats.colorExprError.isEmpty()) result.stats.colorExprError = eEx.message();
                    hasColorExpr = false;
                }
            }
        }

        // 3b. Standing snags & lying deadwood
        if (Snag *snag = ru->snag()) {
            const QVector<DeadTree> &deadTrees = snag->deadTrees();
            for (int di = 0; di < deadTrees.size(); ++di) {
                const DeadTree &dt = deadTrees[di];
                const Species *sp = dt.species();
                if (!sp) continue;

                if (hasDeadFilter) {
                    deadWrapper.setDeadTree(&dt, ru);
                    try {
                        if (!deadFilterExpr.executeBool()) continue;
                    } catch (const IException &eEx) {
                        if (result.stats.deadFilterError.isEmpty()) result.stats.deadFilterError = eEx.message();
                        hasDeadFilter = false;
                    }
                }

                const int spIdx = sp->index();
                uint16_t pakSpId = 0;
                uint8_t spTintSlot = 0;
                if (spIdx >= 0 && static_cast<size_t>(spIdx) < spTable.size() && spTable[static_cast<size_t>(spIdx)].valid) {
                    pakSpId = spTable[static_cast<size_t>(spIdx)].pakSpeciesId;
                    spTintSlot = spTable[static_cast<size_t>(spIdx)].tintSlot;
                } else {
                    pakSpId = mapper.resolveSpeciesId(sp->id().toStdString());
                }

                float wx = 0.0f, wy = 0.0f, wz = 0.0f;
                mCoordMapping.ilandToForest3d(dt.x(), dt.y(), 0.0, wx, wy, wz);
                if (wx < 0.0f || wz < 0.0f || wx > mCachedTerrain.worldWidth() || wz > mCachedTerrain.worldDepth()) {
                    continue;
                }

                // Derive stem height / length by inverting Tree::volume() = vf * dbh^2 * H * 0.0001
                const double dbh = dt.dbh();
                const double vol = dt.volume();
                const double vf = sp->volumeFactor();
                double stemH = 0.0;
                if (vol > 1e-4 && vf > 1e-5 && dbh > 1.0) {
                    stemH = vol / (vf * dbh * dbh * 0.0001);
                }
                if (!std::isfinite(stemH) || stemH < 2.0 || stemH > 60.0) {
                    stemH = std::clamp(2.5 + std::pow(std::max(dbh, 4.0), 0.72) * 1.45, 2.5, 45.0);
                }
                const float h = static_cast<float>(std::clamp(stemH, 2.0, 55.0));

                const uint8_t dc = static_cast<uint8_t>(std::clamp(dt.decayClass(), 1, 5));
                const forest3d::DeathReason reason = mapDeathReason(dt.reason());
                const uint32_t seed =
                    static_cast<uint32_t>(std::llround(dt.x() * 10.0)) * 73856093u ^
                    static_cast<uint32_t>(std::llround(dt.y() * 10.0)) * 19349663u ^
                    static_cast<uint32_t>(di * 83492791u) ^
                    static_cast<uint32_t>(ru->index() * 2654435761u);
                const uint32_t hsh = hashU32(seed);
                const uint8_t yawU8 = static_cast<uint8_t>(hsh & 0xFFu);
                const uint8_t auxU8 = static_cast<uint8_t>((hsh >> 8u) & 0xFFu);
                const uint8_t tintId = (opts.colorMode == Forest3DColorMode::SpeciesColor) ? spTintSlot : 0u;

                forest3d::WorldTreeEntry e{};
                e.x = wx;
                e.z = wz;
                e.height = h;
                e.yaw_u8 = yawU8;
                e.aux_u8 = auxU8;

                if (dt.isStanding()) {
                    static constexpr float kSnagSnapFrac[6] = {1.0f, 1.00f, 0.94f, 0.65f, 0.40f, 0.15f};
                    const bool brokenTop = (dc >= 3u) || (reason == forest3d::DeathReason::Wind);
                    e.model_id = mapper.selectDeadStandingPrototype(pakSpId, dc, brokenTop);
                    e.height = std::max(1.5f, h * kSnagSnapFrac[dc]);
                    e.radius = (dc <= 2u && dt.crownRadius() > 0.2)
                                   ? std::min(static_cast<float>(dt.crownRadius()), h * 0.16f)
                                   : 0.0f;
                    e.y = mCachedTerrain.sampleHeight(wx, wz) - 0.12f;
                    e.flags = forest3d::packTreeFlags(
                        forest3d::LifeState::DeadStanding, dc, reason, false, false, false, tintId);
                    ++result.stats.standingSnags;
                } else {
                    static constexpr float kLogLenFrac[6] = {1.0f, 1.00f, 0.92f, 0.82f, 0.70f, 0.55f};
                    const bool rootPlate = (reason == forest3d::DeathReason::Wind) && (dc <= 3u);
                    e.model_id = mapper.selectDeadLyingPrototype(pakSpId, dc, rootPlate);
                    e.height = std::clamp(h * kLogLenFrac[dc], 2.0f, 55.0f);
                    const float stemR = static_cast<float>(std::clamp(dbh * 0.011, 0.10, 1.15));
                    e.radius = stemR;
                    static constexpr float kLogSinkFrac[6] = {0.0f, 0.0f, 0.0f, 0.03f, 0.08f, 0.14f};
                    e.y = mCachedTerrain.sampleHeight(wx, wz) - stemR * kLogSinkFrac[dc];
                    e.flags = forest3d::packTreeFlags(
                        forest3d::LifeState::DeadLying, dc, reason, false, true, false, tintId);
                    ++result.stats.lyingDeadwood;
                }
                entries.push_back(e);
            }
        }
    }

    // Apply expression color ramp quantization across living trees
    if (opts.colorMode == Forest3DColorMode::ExpressionRamp && !rampSamples.empty()) {
        double vmin = opts.rampMin;
        double vmax = opts.rampMax;
        if (opts.rampAutoRange) {
            vmin = std::numeric_limits<double>::max();
            vmax = -std::numeric_limits<double>::max();
            for (const auto &s : rampSamples) {
                if (s.value < vmin) vmin = s.value;
                if (s.value > vmax) vmax = s.value;
            }
        }
        if (vmax <= vmin + 1e-12) vmax = vmin + 1.0;
        result.stats.computedRampMin = vmin;
        result.stats.computedRampMax = vmax;
        const double invSpan = 1.0 / (vmax - vmin);

        for (const auto &s : rampSamples) {
            const double t = std::clamp((s.value - vmin) * invSpan, 0.0, 1.0);
            const uint8_t slot = static_cast<uint8_t>(1 + std::clamp(static_cast<int>(std::lround(t * 30.0)), 0, 30));
            uint16_t &fl = entries[s.entryIdx].flags;
            fl = static_cast<uint16_t>((fl & ~forest3d::TREE_FLAG_TINT_MASK) |
                                       ((static_cast<uint16_t>(slot) & 0x1Fu) << forest3d::TREE_FLAG_TINT_SHIFT));
        }
    }

    // Spatial tiling (500 m tiles) for sub-centimeter 16-bit GPU coordinate quantization
    forest3d::tileWorldInstances(entries, 500.0f, scene->tiles, scene->instances);

    // -------------------------------------------------------------------------
    // 4. Pack 2x2 m Sapling Grid (< 4 m cohorts)
    // -------------------------------------------------------------------------
    const FloatGrid *lifGrid = model->grid();
    if (lifGrid && !lifGrid->isEmpty()) {
        const float ww = mCachedTerrain.worldWidth();
        const float wd = mCachedTerrain.worldDepth();
        float sapCellSize = 2.0f;
        int sapW = std::max(1, static_cast<int>(std::lround(ww / sapCellSize)));
        int sapH = std::max(1, static_cast<int>(std::lround(wd / sapCellSize)));
        constexpr int kMaxSapGridDim = 4096;
        if (sapW > kMaxSapGridDim || sapH > kMaxSapGridDim) {
            const float scale = static_cast<float>(std::max(sapW, sapH)) / static_cast<float>(kMaxSapGridDim);
            sapCellSize *= scale;
            sapW = std::max(1, static_cast<int>(std::lround(ww / sapCellSize)));
            sapH = std::max(1, static_cast<int>(std::lround(wd / sapCellSize)));
        }

        scene->saplings.width = sapW;
        scene->saplings.height = sapH;
        scene->saplings.cellSize = sapCellSize;
        scene->saplings.cells.assign(static_cast<size_t>(sapW) * static_cast<size_t>(sapH), forest3d::SaplingCellGPU{});

        struct SapCohortTmp {
            uint8_t pakSp1;
            float   height;
            bool    sprout;
            bool    browsed;
            double  nRepr;
        };
        SapCohortTmp eligible3d[SaplingCell::NSapCells];
        SapCohortTmp smallRegen[SaplingCell::NSapCells];

        auto sortDescByHeight = [](SapCohortTmp *arr, int n) {
            for (int a = 1; a < n; ++a) {
                const SapCohortTmp key = arr[a];
                int b = a - 1;
                while (b >= 0 && arr[b].height < key.height) {
                    arr[b + 1] = arr[b];
                    --b;
                }
                arr[b + 1] = key;
            }
        };

        // Largest-remainder proportional slot allocation sorted descending by height
        // so slot 0 is always the tallest dominant stem when distant cells thin to 1 stem.
        auto allocateReinekeSlots = [](const SapCohortTmp *arr, int n, int targetSlots,
                                       SapCohortTmp *outSlots, int &outCount) {
            if (n <= 0 || targetSlots <= 0) return;
            double weights[SaplingCell::NSapCells];
            double sumW = 0.0;
            for (int i = 0; i < n; ++i) {
                weights[i] = std::max(0.0, arr[i].nRepr);
                sumW += weights[i];
            }
            if (sumW <= 1e-9) {
                sumW = static_cast<double>(n);
                for (int i = 0; i < n; ++i) weights[i] = 1.0;
            }

            int counts[SaplingCell::NSapCells] = {};
            double rem[SaplingCell::NSapCells] = {};
            int assigned = 0;
            for (int i = 0; i < n; ++i) {
                const double share = (weights[i] / sumW) * static_cast<double>(targetSlots);
                counts[i] = static_cast<int>(std::floor(share));
                rem[i] = share - static_cast<double>(counts[i]);
                assigned += counts[i];
            }

            // Assign remaining slots by largest fractional remainder (ties broken by tallest cohort first,
            // since `arr` is already sorted descending by height).
            while (assigned < targetSlots) {
                int best = 0;
                double bestRem = -1.0;
                for (int i = 0; i < n; ++i) {
                    if (rem[i] > bestRem) {
                        bestRem = rem[i];
                        best = i;
                    }
                }
                ++counts[best];
                rem[best] = -1.0;
                ++assigned;
            }

            // Preserve species diversity in mixed regeneration: when n <= targetSlots,
            // guarantee at least 1 slot for every distinct cohort.
            if (n <= targetSlots) {
                for (int i = 0; i < n; ++i) {
                    if (counts[i] == 0) {
                        int donor = 0;
                        for (int j = 1; j < n; ++j) {
                            if (counts[j] > counts[donor]) donor = j;
                        }
                        if (counts[donor] > 1) {
                            --counts[donor];
                            counts[i] = 1;
                        }
                    }
                }
            }

            // `arr` is already sorted descending by height, so emitting in order keeps slot 0 tallest.
            for (int i = 0; i < n; ++i) {
                for (int c = 0; c < counts[i] && outCount < 4; ++c) {
                    outSlots[outCount++] = arr[i];
                }
            }
        };

        for (const ResourceUnit *ru : ruList) {
            if (!ru) continue;
            const SaplingCell *cells = ru->saplingCellArray();
            if (!cells) continue;
            const QList<ResourceUnitSpecies *> &ruSp = ru->ruSpecies();
            const QPoint corner = ru->cornerPointOffset();

            for (int iy = 0; iy < cPxPerRU; ++iy) {
                for (int ix = 0; ix < cPxPerRU; ++ix) {
                    const SaplingCell &sc = cells[iy * cPxPerRU + ix];
                    // Do not skip CellEmpty/CellGrass here: StandLoader::loadSaplings(),
                    // ActPlanting, Snapshot::loadSnapshot(), and Globals.addSaplings()
                    // populate slots via SaplingCell::addSapling() without calling checkState().
                    if (sc.state() == SaplingCell::ECellState::CellInvalid) {
                        continue;
                    }

                    // Match EcoVizOut::writePDBFile: divide Reineke represented stems by total occupied cohorts on pixel.
                    int nOccupiedRaw = 0;
                    for (int k = 0; k < SaplingCell::NSapCells; ++k) {
                        if (sc.saplings[k].is_occupied()) ++nOccupiedRaw;
                    }
                    if (nOccupiedRaw == 0) continue;
                    ++result.stats.totalSaplingCells;

                    int n3d = 0;
                    int nSmall = 0;
                    double sumRepr3d = 0.0;
                    double sumReprSmall = 0.0;
                    for (int k = 0; k < SaplingCell::NSapCells; ++k) {
                        const SaplingTree &st = sc.saplings[k];
                        if (!st.is_occupied() || st.species_index < 0 || st.species_index >= ruSp.size()) continue;
                        if (hasSapFilter) {
                            sapWrapper.setSaplingTree(&st, ru);
                            try {
                                if (!sapFilterExpr.executeBool()) continue;
                            } catch (const IException &eEx) {
                                if (result.stats.saplingFilterError.isEmpty()) result.stats.saplingFilterError = eEx.message();
                                hasSapFilter = false;
                                result.stats.saplingFilterApplied = false;
                            }
                        }
                        const ResourceUnitSpecies *rus = ruSp[st.species_index];
                        if (!rus || !rus->species()) continue;
                        const Species *sp = rus->species();
                        const int spIdx = sp->index();
                        uint16_t pakSpId = 0;
                        if (spIdx >= 0 && static_cast<size_t>(spIdx) < spTable.size() && spTable[static_cast<size_t>(spIdx)].valid) {
                            pakSpId = spTable[static_cast<size_t>(spIdx)].pakSpeciesId;
                        } else {
                            pakSpId = mapper.resolveSpeciesId(sp->id().toStdString());
                        }
                        const double nRepr = std::max(
                            0.0,
                            sp->saplingGrowthParameters().representedStemNumberH(st.height) / static_cast<double>(nOccupiedRaw));
                        const SapCohortTmp item{
                            static_cast<uint8_t>(std::min<uint16_t>(static_cast<uint16_t>(pakSpId + 1u), 63u)),
                            st.height,
                            st.is_sprout(),
                            st.is_browsed(),
                            nRepr
                        };
                        if (st.height >= 0.25f) {
                            eligible3d[n3d++] = item;
                            sumRepr3d += nRepr;
                        } else if (st.height > 0.0f) {
                            smallRegen[nSmall++] = item;
                            sumReprSmall += nRepr;
                        }
                    }
                    if (n3d == 0 && nSmall == 0) continue;

                    sortDescByHeight(eligible3d, n3d);
                    sortDescByHeight(smallRegen, nSmall);

                    SapCohortTmp packedSlots[4];
                    int nPack = 0;
                    bool dense = false;
                    if (n3d > 0) {
                        const int n3dSlots = std::clamp(static_cast<int>(std::lround(sumRepr3d)), 1, 4);
                        allocateReinekeSlots(eligible3d, n3d, n3dSlots, packedSlots, nPack);
                        dense = (sumRepr3d >= 3.5 || n3dSlots >= 3);
                        if (nPack < 4 && nSmall > 0) {
                            const int nSmallWant = std::clamp(static_cast<int>(std::lround(sumReprSmall)), 1, 4);
                            const int nSmallSlots = std::min(4 - nPack, nSmallWant);
                            allocateReinekeSlots(smallRegen, nSmall, nSmallSlots, packedSlots, nPack);
                        }
                    } else {
                        const int nSmallSlots = std::clamp(static_cast<int>(std::lround(sumReprSmall)), 1, 4);
                        allocateReinekeSlots(smallRegen, nSmall, nSmallSlots, packedSlots, nPack);
                        dense = (sumReprSmall >= 3.5 || nSmallSlots >= 3);
                    }
                    if (nPack == 0) continue;

                    const QPointF p = lifGrid->cellCenterPoint(QPoint(corner.x() + ix, corner.y() + iy));
                    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
                    mCoordMapping.ilandToForest3d(p.x(), p.y(), 0.0, wx, wy, wz);
                    const int col = static_cast<int>(std::floor(wx / sapCellSize));
                    const int row = static_cast<int>(std::floor(wz / sapCellSize));
                    if (col < 0 || col >= sapW || row < 0 || row >= sapH) continue;

                    forest3d::SaplingCellGPU &gpuCell =
                        scene->saplings.cells[static_cast<size_t>(row) * static_cast<size_t>(sapW) + static_cast<size_t>(col)];
                    uint16_t packedNew[4] = {};
                    for (int s = 0; s < nPack; ++s) {
                        // Clamp < 0.25 m seedlings to <= 0.20 m so 5 cm quantization (h5 = 1..4)
                        // never rounds up to 0.25 m and accidentally spawns a 3D sapling model.
                        const float hPack = (packedSlots[s].height < 0.25f)
                                                ? std::min(packedSlots[s].height, 0.20f)
                                                : packedSlots[s].height;
                        packedNew[s] = forest3d::packSaplingSlot(
                            packedSlots[s].pakSp1, hPack, packedSlots[s].sprout, packedSlots[s].browsed, dense);
                    }
                    const bool hasExisting = (sapCellSize > 2.01f) &&
                        ((gpuCell.slot(0) | gpuCell.slot(1) | gpuCell.slot(2) | gpuCell.slot(3)) != 0u);
                    if (hasExisting) {
                        uint16_t merged[8] = {};
                        int nMerged = 0;
                        for (int s = 0; s < 4; ++s) {
                            if (gpuCell.slot(s) != 0u) merged[nMerged++] = gpuCell.slot(s);
                        }
                        for (int s = 0; s < nPack; ++s) {
                            if (packedNew[s] != 0u) merged[nMerged++] = packedNew[s];
                        }
                        for (int a = 1; a < nMerged; ++a) {
                            const uint16_t key = merged[a];
                            const uint16_t keyH = (key >> 6u) & 0x7Fu;
                            int b = a - 1;
                            while (b >= 0 && ((merged[b] >> 6u) & 0x7Fu) < keyH) {
                                merged[b + 1] = merged[b];
                                --b;
                            }
                            merged[b + 1] = key;
                        }
                        for (int s = 0; s < 4; ++s) {
                            gpuCell.slot(s) = (s < nMerged) ? merged[s] : 0u;
                        }
                    } else {
                        for (int s = 0; s < 4; ++s) {
                            gpuCell.slot(s) = (s < nPack) ? packedNew[s] : 0u;
                        }
                    }
                    ++result.stats.matchedSaplingCells;
                    ++result.stats.saplingCellsPopulated;
                    result.stats.saplingCohortsPacked += nPack;
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // 5. Pack 2x2 m Understory Grid (top 3 co-occurring PFT layers per cell)
    // -------------------------------------------------------------------------
    Understory *us = model->understory();
    if (Model::settings().understoryEnabled && us && us->isValid() && lifGrid && !lifGrid->isEmpty()) {
        const auto &pftList = us->PFTs();
        int maxPftIdx = -1;
        for (const UnderstoryPFT *pft : pftList) {
            if (pft && pft->index() > maxPftIdx) maxPftIdx = pft->index();
        }
        std::vector<uint8_t> pftToRuntimeId(static_cast<size_t>(std::max(0, maxPftIdx + 1)), 0u);
        std::vector<uint8_t> pftToBaseId(static_cast<size_t>(std::max(0, maxPftIdx + 1)), 1u);
        std::vector<forest3d::UnderstoryPftEntry> &rtTable = scene->understory.pftTable;
        rtTable.clear();

        auto findOrAddRuntimePft = [&](const forest3d::UnderstoryPftEntry &candidate) -> uint8_t {
            for (size_t i = 0; i < rtTable.size(); ++i) {
                const auto &e = rtTable[i];
                if (e.basePakPftId == candidate.basePakPftId &&
                    e.hasColorOverride == candidate.hasColorOverride &&
                    (!e.hasColorOverride ||
                     (e.colorRgba[0] == candidate.colorRgba[0] &&
                      e.colorRgba[1] == candidate.colorRgba[1] &&
                      e.colorRgba[2] == candidate.colorRgba[2]))) {
                    return static_cast<uint8_t>(i + 1u);
                }
            }
            if (rtTable.size() < 63u) {
                rtTable.push_back(candidate);
                return static_cast<uint8_t>(rtTable.size());
            }
            // > 63 distinct tuples: fall back to matching un-tinted base archetype if present
            for (size_t i = 0; i < rtTable.size(); ++i) {
                if (rtTable[i].basePakPftId == candidate.basePakPftId && !rtTable[i].hasColorOverride) {
                    return static_cast<uint8_t>(i + 1u);
                }
            }
            return 1u;
        };

        for (const UnderstoryPFT *pft : pftList) {
            if (!pft || pft->index() < 0) continue;
            forest3d::UnderstoryPftEntry entry{};
            entry.basePakPftId = resolveBaseUnderstoryPakPftId(pft);
            entry.hasColorOverride = parseOptionalPftColor(pft->color(), entry.colorRgba);
            const size_t idx = static_cast<size_t>(pft->index());
            pftToBaseId[idx] = entry.basePakPftId;
            pftToRuntimeId[idx] = findOrAddRuntimePft(entry);
        }

        const auto &stateList = us->states();
        struct PackedUsState {
            uint8_t runtimePftId = 0u;
            uint8_t sizeState    = 0u;
            float   cover01      = 0.0f;
            float   heightM      = 0.0f;
            float   rankWeight   = 0.0f;
        };
        std::vector<PackedUsState> stateTable(static_cast<size_t>(stateList.size()));
        for (int si = 0; si < stateList.size(); ++si) {
            const UnderstoryState *st = stateList[si];
            if (!st || !st->pft() || st->pft()->index() < 0) continue;
            const size_t pIdx = static_cast<size_t>(st->pft()->index());
            if (pIdx >= pftToRuntimeId.size()) continue;
            const uint8_t rtId = pftToRuntimeId[pIdx];
            if (rtId == 0u) continue;
            const uint8_t baseId = pftToBaseId[pIdx];
            const float hM = static_cast<float>(std::clamp(st->height(), 0.0, 4.0));
            const float cov = static_cast<float>(std::clamp(st->cover(), 0.0, 1.0));
            PackedUsState ps{};
            ps.runtimePftId = rtId;
            ps.sizeState = forest3d::quantizeUnderstorySizeState(baseId, hM);
            ps.cover01 = cov;
            ps.heightM = hM;
            ps.rankWeight = cov * std::max(0.25f, hM);
            stateTable[static_cast<size_t>(si)] = ps;
        }

        const float ww = mCachedTerrain.worldWidth();
        const float wd = mCachedTerrain.worldDepth();
        float usCellSize = 2.0f;
        int usW = std::max(1, static_cast<int>(std::lround(ww / usCellSize)));
        int usH = std::max(1, static_cast<int>(std::lround(wd / usCellSize)));
        constexpr int kMaxUsGridDim = 4096;
        if (usW > kMaxUsGridDim || usH > kMaxUsGridDim) {
            const float scale = static_cast<float>(std::max(usW, usH)) / static_cast<float>(kMaxUsGridDim);
            usCellSize *= scale;
            usW = std::max(1, static_cast<int>(std::lround(ww / usCellSize)));
            usH = std::max(1, static_cast<int>(std::lround(wd / usCellSize)));
        }

        scene->understory.width = usW;
        scene->understory.height = usH;
        scene->understory.cellSize = usCellSize;
        scene->understory.cells.assign(static_cast<size_t>(usW) * static_cast<size_t>(usH), forest3d::UnderstoryCell{});

        struct UsLayerTmp {
            uint8_t runtimePftId;
            uint8_t sizeState;
            float   cover01;
            float   rankWeight;
        };

        for (const ResourceUnit *ru : ruList) {
            if (!ru || ru->index() < 0) continue;
            const UnderstoryRU *usRu = us->understoryRU(ru->index());
            if (!usRu) continue;
            const QPoint corner = ru->cornerPointOffset();

            for (int iy = 0; iy < cPxPerRU; ++iy) {
                for (int ix = 0; ix < cPxPerRU; ++ix) {
                    const UnderstoryCell *uc = usRu->cell(iy * cPxPerRU + ix);
                    if (!uc || !uc->isValid()) continue;

                    const int gx = corner.x() + ix;
                    const int gy = corner.y() + iy;
                    const QPointF p = lifGrid->cellCenterPoint(QPoint(gx, gy));
                    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
                    mCoordMapping.ilandToForest3d(p.x(), p.y(), 0.0, wx, wy, wz);
                    const int col = static_cast<int>(std::floor(wx / usCellSize));
                    const int row = static_cast<int>(std::floor(wz / usCellSize));
                    if (col < 0 || col >= usW || row < 0 || row >= usH) continue;

                    const float lif = std::clamp(lifGrid->constValueAtIndex(gx, gy), 0.0f, 1.0f);
                    const uint8_t lifU8 = static_cast<uint8_t>(std::lround(lif * 255.0f));

                    UsLayerTmp layers[UnderstoryCell::NSlots];
                    int nLayers = 0;
                    const auto &plants = uc->plants();
                    for (int k = 0; k < UnderstoryCell::NSlots; ++k) {
                        if (!plants[k].isLiving()) continue;
                        const int sid = static_cast<int>(plants[k].stateId());
                        if (sid < 0 || static_cast<size_t>(sid) >= stateTable.size()) continue;
                        const PackedUsState &ps = stateTable[static_cast<size_t>(sid)];
                        if (ps.runtimePftId == 0u || ps.cover01 <= 0.01f) continue;

                        // Merge duplicate (runtimePftId, sizeState) within the same cell
                        bool merged = false;
                        for (int m = 0; m < nLayers; ++m) {
                            if (layers[m].runtimePftId == ps.runtimePftId && layers[m].sizeState == ps.sizeState) {
                                layers[m].cover01 = std::min(1.0f, layers[m].cover01 + ps.cover01);
                                layers[m].rankWeight = layers[m].cover01 * std::max(0.25f, ps.heightM);
                                merged = true;
                                break;
                            }
                        }
                        if (!merged) {
                            layers[nLayers++] = UsLayerTmp{ps.runtimePftId, ps.sizeState, ps.cover01, ps.rankWeight};
                        }
                    }

                    forest3d::UnderstoryCell &gpuCell =
                        scene->understory.cells[static_cast<size_t>(row) * static_cast<size_t>(usW) + static_cast<size_t>(col)];
                    const bool wasValid = (gpuCell.flags_u8 & forest3d::UNDERSTORY_CELL_VALID) != 0u;
                    gpuCell.flags_u8 |= forest3d::UNDERSTORY_CELL_VALID;
                    if (usCellSize > 2.01f && wasValid) {
                        gpuCell.lif_u8 = static_cast<uint8_t>((static_cast<uint16_t>(gpuCell.lif_u8) + lifU8) / 2u);
                    } else {
                        gpuCell.lif_u8 = lifU8;
                    }

                    if (nLayers == 0) continue;

                    // Insertion sort descending by rankWeight so top 3 layers win
                    for (int a = 1; a < nLayers; ++a) {
                        const UsLayerTmp key = layers[a];
                        int b = a - 1;
                        while (b >= 0 && layers[b].rankWeight < key.rankWeight) {
                            layers[b + 1] = layers[b];
                            --b;
                        }
                        layers[b + 1] = key;
                    }

                    uint16_t packedNew[3] = {};
                    const int nPack = std::min(nLayers, 3);
                    for (int s = 0; s < nPack; ++s) {
                        packedNew[s] = forest3d::packUnderstoryLayer(
                            layers[s].runtimePftId, layers[s].sizeState, layers[s].cover01);
                    }

                    const bool hasExisting = (usCellSize > 2.01f) &&
                        ((gpuCell.layers[0] | gpuCell.layers[1] | gpuCell.layers[2]) != 0u);
                    if (hasExisting) {
                        uint16_t combined[6] = {};
                        float scores[6] = {};
                        int nComb = 0;
                        auto appendPacked = [&](uint16_t pk) {
                            if (pk == 0u) return;
                            uint8_t pid = 0u, sz = 0u;
                            float cov = 0.0f;
                            forest3d::unpackUnderstoryLayer(pk, pid, sz, cov);
                            combined[nComb] = pk;
                            scores[nComb] = static_cast<float>(sz + 1u) * cov;
                            ++nComb;
                        };
                        for (int s = 0; s < 3; ++s) appendPacked(gpuCell.layers[s]);
                        for (int s = 0; s < nPack; ++s) appendPacked(packedNew[s]);
                        for (int a = 1; a < nComb; ++a) {
                            const uint16_t keyP = combined[a];
                            const float keyS = scores[a];
                            int b = a - 1;
                            while (b >= 0 && scores[b] < keyS) {
                                combined[b + 1] = combined[b];
                                scores[b + 1] = scores[b];
                                --b;
                            }
                            combined[b + 1] = keyP;
                            scores[b + 1] = keyS;
                        }
                        for (int s = 0; s < 3; ++s) {
                            gpuCell.layers[s] = (s < nComb) ? combined[s] : 0u;
                        }
                    } else {
                        for (int s = 0; s < 3; ++s) {
                            gpuCell.layers[s] = (s < nPack) ? packedNew[s] : 0u;
                        }
                    }

                    ++result.stats.understoryCellsPopulated;
                    result.stats.understoryLayersPacked += nPack;
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // 6. Compute sensible default overview & close-up cameras centered on model extent
    // -------------------------------------------------------------------------
    computeDefaultCameras(model, scene->defaultCamera, scene->closeupCamera);

    result.stats.buildMs = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
    result.scene = std::move(scene);
    return result;
}

forest3d::OverlayImage Forest3DBridge::buildOverlay(Model *model,
                                                    Forest3DOverlayKind kind,
                                                    float opacity) const {
    forest3d::OverlayImage ov{};
    if (!model || !model->isSetup() || kind == Forest3DOverlayKind::None || opacity <= 0.001f) {
        return ov;
    }
    if (!mCachedTerrain.isValid() || !mCoordMapping.isValid()) return ov;

    const float ww = mCachedTerrain.worldWidth();
    const float wd = mCachedTerrain.worldDepth();
    // Choose clean overlay resolution (proportionally scaled to <= 1024 px on longest edge)
    const int maxDim = 1024;
    const float cellTarget = (kind == Forest3DOverlayKind::LightField) ? 2.0f : 10.0f;
    int ow = std::max(16, static_cast<int>(std::lround(ww / cellTarget)));
    int oh = std::max(16, static_cast<int>(std::lround(wd / cellTarget)));
    if (ow > maxDim || oh > maxDim) {
        const float sc = static_cast<float>(maxDim) / static_cast<float>(std::max(ow, oh));
        ow = std::max(16, static_cast<int>(std::lround(ow * sc)));
        oh = std::max(16, static_cast<int>(std::lround(oh * sc)));
    }

    ov.width = ow;
    ov.height = oh;
    ov.opacity = std::clamp(opacity, 0.0f, 1.0f);
    ov.rgba.assign(static_cast<size_t>(ow) * static_cast<size_t>(oh) * 4u, 0u);

    const MapGrid *standGrid = model->standGrid();
    const HeightGrid *heightGrid = model->heightGrid();
    const FloatGrid *lifGrid = model->grid();
    const float elevSpan = std::max(mCachedTerrain.maxElev - mCachedTerrain.minElev, 1.0f);

    float maxDomH = 40.0f;
    if (kind == Forest3DOverlayKind::DominantHeight && heightGrid && !heightGrid->isEmpty()) {
        float mh = 1.0f;
        for (const HeightGridValue *p = heightGrid->begin(); p != heightGrid->end(); ++p) {
            if (p->isValid() && p->height > mh) mh = p->height;
        }
        maxDomH = std::max(mh, 5.0f);
    }

    for (int py = 0; py < oh; ++py) {
        // Row 0 = v = 0 = wz = 0 (North), Row oh-1 = v = 1 = wz = wd (South)
        const float wz = (static_cast<float>(py) + 0.5f) / static_cast<float>(oh) * wd;
        for (int px = 0; px < ow; ++px) {
            const float wx = (static_cast<float>(px) + 0.5f) / static_cast<float>(ow) * ww;
            double ix = 0.0, iy = 0.0, iz = 0.0;
            mCoordMapping.forest3dToIland(wx, 0.0f, wz, ix, iy, iz);
            const QPointF pt(ix, iy);

            uint8_t r = 0, g = 0, b = 0, a = 0;
            if (kind == Forest3DOverlayKind::StandGrid) {
                if (standGrid && standGrid->isValid() && standGrid->grid().coordValid(pt)) {
                    const int sid = standGrid->grid().constValueAt(pt);
                    if (sid >= 0) {
                        const uint32_t h = hashU32(static_cast<uint32_t>(sid) * 2654435761u + 17u);
                        const QColor c = QColor::fromHsv(static_cast<int>(h % 360u),
                                                         150 + static_cast<int>((h >> 9u) % 85u),
                                                         160 + static_cast<int>((h >> 17u) % 75u));
                        r = static_cast<uint8_t>(c.red());
                        g = static_cast<uint8_t>(c.green());
                        b = static_cast<uint8_t>(c.blue());
                        a = 255u;
                    }
                }
            } else if (kind == Forest3DOverlayKind::DominantHeight) {
                if (heightGrid && !heightGrid->isEmpty() && heightGrid->coordValid(pt)) {
                    const HeightGridValue &hv = heightGrid->constValueAt(pt);
                    if (hv.isValid()) {
                        const double t = std::clamp(static_cast<double>(hv.height) / static_cast<double>(maxDomH), 0.0, 1.0);
                        unpackRgba8(sampleRampRgba(Forest3DRampPalette::Viridis, t), r, g, b, a);
                    }
                }
            } else if (kind == Forest3DOverlayKind::LightField) {
                if (lifGrid && !lifGrid->isEmpty() && lifGrid->coordValid(pt)) {
                    const double t = std::clamp(static_cast<double>(lifGrid->constValueAt(pt)), 0.0, 1.0);
                    unpackRgba8(sampleRampRgba(Forest3DRampPalette::YlGnBu, 1.0 - t), r, g, b, a);
                }
            } else if (kind == Forest3DOverlayKind::ElevationDem) {
                const float h = mCachedTerrain.sampleHeight(wx, wz);
                const double t = std::clamp(static_cast<double>((h - mCachedTerrain.minElev) / elevSpan), 0.0, 1.0);
                unpackRgba8(sampleRampRgba(Forest3DRampPalette::Turbo, t), r, g, b, a);
            }

            const size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(ow) + static_cast<size_t>(px)) * 4u;
            ov.rgba[idx + 0u] = r;
            ov.rgba[idx + 1u] = g;
            ov.rgba[idx + 2u] = b;
            ov.rgba[idx + 3u] = a;
        }
    }

    return ov;
}
