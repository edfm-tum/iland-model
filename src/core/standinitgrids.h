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

#ifndef STANDINITGRIDS_H
#define STANDINITGRIDS_H

#include <QHash>
#include <QPair>
#include <QPoint>
#include <QRectF>
#include <QString>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "grid.h"

class Expression;
class MapGrid;
class SpeciesSet;

/** Bottom-up iterative segment tree for O(log M) weighted sampling and drift-free point updates. */
class SumTree
{
public:
    SumTree() = default;
    explicit SumTree(int n) { resize(n); }

    /// Resize tree for n leaves and reset all weights to 0.
    void resize(int n);
    /// Set leaf weight at idx prior to build().
    void setLeaf(int idx, double w);
    /// Build internal node sums bottom-up in O(n).
    void build();
    /// Update a single leaf weight at idx and propagate sums upward in O(log n).
    void update(int idx, double newW);

    /// Total weight across all leaves.
    double total() const { return mTree.size() > 1 ? mTree[1] : 0.0; }
    int size() const { return mN; }

    /// Sample a leaf index in [0, size()-1] proportional to leaf weights given u01 in [0, 1).
    int sample(double u01) const;

private:
    int mN = 0;
    int mP = 1;
    std::vector<double> mTree;
};

/** 10m floating-point canopy height constraint grid aligned to Model::heightGrid(). */
class InitHeightGrid
{
public:
    /// Load canopy top heights from a GeoTIFF (.tif) or ESRI ASCII (.asc) raster.
    bool loadFromFile(const QString &fileName);
    /// Copy integer heights from an existing MapGrid (for setInitHeightGrid compatibility).
    bool loadFromMapGrid(const MapGrid &mg);
    /// Populate directly from a Grid<float> (used by unit tests).
    void setupFromGrid(const Grid<float> &src);

    bool isValid() const { return !mGrid.isEmpty(); }
    /// Return top height (m) at 10m grid index, or -1.f for NoData/invalid indices.
    float valueAtIndex(const QPoint &idx) const;

private:
    Grid<float> mGrid;
};

/** 10m categorical RS tree species grid paired with a species-by-RS-class affinity matrix. */
class InitSpeciesGrid
{
public:
    /// Load species affinity matrix from CSV file on disk.
    void loadMapping(const QString &csvFileName, const SpeciesSet *speciesSet);
    /// Parse species affinity matrix from CSV text using a SpeciesSet.
    void loadMappingFromContent(const QString &csvContent, const SpeciesSet *speciesSet,
                                const QString &sourceName = QString());
    /// Parse species affinity matrix from CSV text using explicit (speciesId, isConiferous) list (for unit tests).
    void loadMappingFromContent(const QString &csvContent,
                                const QVector<QPair<QString, bool>> &speciesInfo,
                                const QString &sourceName = QString());

    /// Load categorical 10m RS raster (.tif or .asc) aligned to Model::heightGrid().
    bool loadRaster(const QString &fileName);
    /// Populate categorical grid directly from integer class codes (for unit tests).
    void setupFromCodeGrid(const Grid<int> &codeGrid);

    bool isValid() const { return !mCatGrid.isEmpty() && mClassCount > 0 && mSpeciesCount > 0; }
    int classCount() const { return mClassCount; }
    int speciesCount() const { return mSpeciesCount; }

    /// Thread-safe calculation of per-species x per-pixel raw species suitability scores [S x M].
    /// Orphan RS classes (absent from standSpeciesIndices) can be normalized to the best-matching
    /// species present in the stand; NoData pixels receive the stand's classified mean score.
    void computeStandScores(const QVector<QPoint> &pixelOffsets,
                            const QVector<int> &standSpeciesIndices,
                            bool normalizeOrphans,
                            std::vector<float> &outScores) const;

private:
    QVector<QString> mClassNames;
    QHash<int, int> mCodeToCol;
    int mSpeciesCount = 0;
    int mClassCount = 0;
    std::vector<float> mAffinity;
    Grid<int16_t> mCatGrid;
};

/** Compact 10m bitmask recording which species have adult trees on each 10x10m cell. */
class AdultSpeciesGrid
{
public:
    /// Allocate zero-initialized 10m grid matching Model::heightGrid().
    void setup(const QRectF &metricRect, double cellsize, int speciesCount);
    bool isValid() const { return mSizeX > 0 && mSizeY > 0 && mSpeciesCount > 0; }

    /// Mark species index spIdx as present as an adult tree on 10m pixel px10m.
    void mark(const QPoint &px10m, int spIdx);

    /// Thread-safe seed-source multiplier: 1.0 on cell, intermediate on 8-neighbors, baseWeight elsewhere.
    double seedWeight(const QPoint &px10m, int spIdx, double baseWeight) const;

private:
    bool hasSpecies(int x, int y, int spIdx) const;

    int mSizeX = 0;
    int mSizeY = 0;
    int mSpeciesCount = 0;
    int mWordsPerCell = 1;
    std::vector<uint64_t> mBits;
};

/** Pure scoring, stocking, and RNG seed helpers shared by tree and sapling initialization. */
namespace StandInitMath {

/// Tree height suitability weight against 10m top canopy height hMax, with smooth exponential tail fallback.
double heightFitWeight(double h, double hMax, const Expression *fitExpr, bool &usedFallback);

/// Sapling height suitability weight (does not penalize understory saplings under tall canopies).
double saplingHeightWeight(double h, double hMax, const Expression *fitExpr);

/// Attenuate RS species score toward neutral 1.0 below the canopy using canopyExpr(relH) * speciesWeight.
double canopyAttenuatedSpeciesScore(double rawScore, double relH, const Expression *canopyExpr, double speciesWeight = 1.0);

/// Local Reineke stocking weight for density in [-1, 1] and soft stocking cap lMax (0 = disabled).
double stockingWeight(double load, double density, double lMax);

/// Approximate adult maximum Reineke R (stems/ha at dg=25cm) scaled mildly by lightResponseClass (1..5 -> 800..1200).
double adultReinekeR(double lightResponseClass);

/// Reineke relative stocking contribution of a single tree on one 10x10m (0.01 ha) cell (adultR in stems/ha at dg=25cm).
double reinekeLoad(double dbhCm, double adultR);

/// Stand dominant height h_top estimated from the tallest k trees in the stand's tree list.
double standTopHeight(std::vector<float> heights, double areaHa);

/// Cap represented stems per 2x2m sapling cell at maxStemsPerHa / 2500 (0 = uncapped Reineke).
double cappedRepresentedStemsPerCell(double reinekePerCell, double maxStemsPerHa);

/// Deterministic SplitMix32 seed mixer for per-stand RNG streams.
uint32_t mixStandSeed(uint32_t masterSeed, int standId);

} // namespace StandInitMath

#endif // STANDINITGRIDS_H
