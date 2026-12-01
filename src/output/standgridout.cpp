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

#include "standgridout.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "deadtree.h"
#include "debugtimer.h"
#include "mapgrid.h"
#include "model.h"
#include "resourceunit.h"
#include "resourceunitspecies.h"
#include "saplings.h"
#include "snag.h"
#include "species.h"
#include "speciesset.h"
#include "tree.h"

namespace {

struct StandGridSpeciesStat
{
    const Species *species = nullptr;
    int treeCount = 0;
    double sumDbh = 0.;
    double sumHeight = 0.;
    double sumVolume = 0.;
    double sumBasalArea = 0.;
    double sumLeafArea = 0.;
    double sumTreeBiomass = 0.;
    int cohortCount = 0;
    double sumSaplingHeight = 0.;
    double livingSaplings = 0.;
    double sumSnagVolume = 0.;
};

struct StandAgg
{
    int standId = -1;
    int stockablePixels = 0;
    std::vector<StandGridSpeciesStat> speciesStats;
};

} // namespace

StandGridOut::StandGridOut()
{
    setName("Stand grid aggregates by species", "standgrid");
    setDescription("Output of vegetation state aggregates on the level of stand polygons (from the stand grid) x species. " \
                   "Values are always aggregated per hectare of stockable forest area within each stand polygon " \
                   "(counted from stockable 10m pixels inside active resource units).\n" \
                   "The output is created at the end of the simulation year (and for the initial state at year 'startyear-1').\n" \
                   "Use 'condition' (variable 'year') to control the output years, and 'filter' (variable 'id') to restrict the output to specific stand IDs " \
                   "(negative stand IDs are always skipped; stand ID 0 is included unless filtered out).\n" \
                   "By default, 'model.world.standGrid' is used; you can specify an alternative raster in 'mapFileName' or set a custom Map in JavaScript via Globals.useSpecialMapForOutputs().\n" \
                   "The 'snag_volume_m3' column reports the stem volume of individually tracked standing dead trees (requires carbon cycle and 'swdDBHSingle').");

    columns() << OutputColumn::year()
              << OutputColumn("stand_id", "ID of the stand polygon in the stand grid", OutInteger)
              << OutputColumn::species()
              << OutputColumn("area_ha", "stockable forest area of the stand polygon (in ha)", OutDouble)
              << OutputColumn("count_ha", "tree count (living, >4m height) per ha", OutDouble)
              << OutputColumn("dbh_avg_cm", "average dbh (cm) of living trees (>4m)", OutDouble)
              << OutputColumn("height_avg_m", "average tree height (m) of living trees (>4m)", OutDouble)
              << OutputColumn("volume_m3", "standing volume (geometry, taper factor) of living trees (>4m) (m3/ha)", OutDouble)
              << OutputColumn("total_carbon_kg", "total carbon in living biomass (aboveground compartments and roots of trees >4m plus regeneration layer) (kg/ha)", OutDouble)
              << OutputColumn("basal_area_m2", "total basal area at breast height of living trees (>4m) (m2/ha)", OutDouble)
              << OutputColumn("LAI", "Leaf Area Index (m2/m2) of living trees (>4m)", OutDouble)
              << OutputColumn("cohort_count_ha", "number of cohorts in the regeneration layer (<4m) per ha", OutDouble)
              << OutputColumn("cohort_basal_area", "basal area (m2/ha) of saplings (>1.3m and <4m)", OutDouble)
              << OutputColumn("snag_volume_m3", "stem volume at time of death (m3/ha) of individually tracked standing dead trees (snags)", OutDouble);
}

StandGridOut::~StandGridOut() = default;

void StandGridOut::setStandGrid(const MapGrid *mapgrid)
{
    mOwnedStandGrid.reset();
    mStandGrid = mapgrid;
}

void StandGridOut::setup()
{
    mOwnedStandGrid.reset();
    mStandGrid = nullptr;

    mCondition.setExpression(settings().value(".condition", ""));
    mFilter.setExpression(settings().value(".filter", ""));
    mMapFileName = settings().value(".mapFileName", "").trimmed();
}

void StandGridOut::exec()
{
    if (!mCondition.isEmpty()) {
        if (!mCondition.calculateBool(GlobalSettings::instance()->currentYear()))
            return;
    }

    Model *m = GlobalSettings::instance()->model();
    if (!m)
        return;

    const MapGrid *grid = mStandGrid;
    if (!grid && !mMapFileName.isEmpty()) {
        mOwnedStandGrid = std::make_unique<MapGrid>(GlobalSettings::instance()->path(mMapFileName), false);
        if (!mOwnedStandGrid->isValid())
            throw IException(QString("StandGridOut: failed to load stand grid from '%1'.").arg(mMapFileName));
        mStandGrid = mOwnedStandGrid.get();
        grid = mStandGrid;
    }
    if (!grid)
        grid = m->standGrid();

    if (!grid || !grid->isValid()) {
        throw IException("StandGridOut: no valid stand grid available! Enable 'model.world.standGrid', "
                         "set 'output.standgrid.mapFileName', or call Globals.useSpecialMapForOutputs().");
    }

    const HeightGrid *hg = m->heightGrid();
    const Grid<int> &sg = grid->grid();
    if (!hg || hg->isEmpty() || sg.sizeX() != hg->sizeX() || sg.sizeY() != hg->sizeY()) {
        throw IException("StandGridOut: stand grid dimensions do not match the model height grid.");
    }

    SpeciesSet *speciesSet = m->speciesSet();
    if (!speciesSet)
        return;
    const int nSpecies = speciesSet->count();
    if (nSpecies <= 0)
        return;

    DebugTimer timer("StandGridOut::exec");

    std::vector<StandAgg> stands;
    QHash<int, int> standIndexMap; // stand_id -> index in stands, or -1 if excluded by mFilter

    auto resolveStandIdx = [&](int sid) -> int {
        if (sid < 0)
            return -1;
        auto it = standIndexMap.constFind(sid);
        if (it != standIndexMap.constEnd())
            return it.value();

        if (!mFilter.isEmpty() && !mFilter.calculateBool(static_cast<double>(sid))) {
            standIndexMap.insert(sid, -1);
            return -1;
        }
        const int idx = static_cast<int>(stands.size());
        stands.push_back(StandAgg{sid, 0, std::vector<StandGridSpeciesStat>(static_cast<size_t>(nSpecies))});
        standIndexMap.insert(sid, idx);
        return idx;
    };

    // Pass 1: count stockable 10m pixels per stand polygon and aggregate saplings in 10m blocks
    const bool hasSaplings = (m->saplings() != nullptr);
    for (const ResourceUnit *ru : m->ruList()) {
        if (!ru || ru->id() == -1)
            continue;

        const QPoint corner = ru->cornerPointOffset();
        const int hx0 = corner.x() / cPxPerHeight;
        const int hy0 = corner.y() / cPxPerHeight;
        SaplingCell *sapCells = hasSaplings ? ru->saplingCellArray() : nullptr;

        for (int dy = 0; dy < cHeightPerRU; ++dy) {
            const int hy = hy0 + dy;
            for (int dx = 0; dx < cHeightPerRU; ++dx) {
                const int hx = hx0 + dx;
                if (!hg->constValueAtIndex(hx, hy).isValid())
                    continue;

                const int sid = sg.constValueAtIndex(hx, hy);
                const int standIdx = resolveStandIdx(sid);
                if (standIdx < 0)
                    continue;

                StandAgg &stand = stands[standIdx];
                stand.stockablePixels++;

                if (!sapCells)
                    continue;

                for (int sy = 0; sy < cPxPerHeight; ++sy) {
                    const int py = dy * cPxPerHeight + sy;
                    const int rowOffset = py * cPxPerRU + dx * cPxPerHeight;
                    for (int sx = 0; sx < cPxPerHeight; ++sx) {
                        SaplingCell &sc = sapCells[rowOffset + sx];
                        if (sc.state() == SaplingCell::ECellState::CellInvalid)
                            continue;
                        const int nOnPx = sc.n_occupied();
                        if (nOnPx == 0)
                            continue;

                        for (int k = 0; k < SaplingCell::NSapCells; ++k) {
                            const SaplingTree &st = sc.saplings[k];
                            if (!st.is_occupied())
                                continue;
                            ResourceUnitSpecies *rus = st.resourceUnitSpecies(ru);
                            if (!rus || !rus->species())
                                continue;
                            const Species *sp = rus->species();
                            const int sidx = sp->index();
                            if (sidx < 0 || static_cast<size_t>(sidx) >= stand.speciesStats.size())
                                continue;

                            StandGridSpeciesStat &stat = stand.speciesStats[sidx];
                            if (!stat.species)
                                stat.species = sp;
                            stat.cohortCount++;
                            stat.sumSaplingHeight += st.height;
                            if (st.height > 1.3f) {
                                stat.livingSaplings += sp->saplingGrowthParameters().representedStemNumberH(st.height)
                                                       / static_cast<double>(nOnPx);
                            }
                        }
                    }
                }
            }
        }
    }

    // Pass 2: aggregate living trees and standing dead trees across active RUs
    const bool trackSnags = m->settings().carbonCycleEnabled;
    for (const ResourceUnit *ru : m->ruList()) {
        if (!ru || ru->id() == -1)
            continue;

        for (const Tree &tree : ru->constTrees()) {
            if (tree.isDead())
                continue;
            const QPoint pos = tree.positionIndex();
            const int hx = pos.x() / cPxPerHeight;
            const int hy = pos.y() / cPxPerHeight;
            if (!hg->isIndexValid(hx, hy) || !hg->constValueAtIndex(hx, hy).isValid())
                continue;

            const int sid = sg.constValueAtIndex(hx, hy);
            if (sid < 0)
                continue;
            const int standIdx = standIndexMap.value(sid, -1);
            if (standIdx < 0)
                continue;

            const Species *sp = tree.species();
            if (!sp)
                continue;
            const int sidx = sp->index();
            if (sidx < 0 || static_cast<size_t>(sidx) >= stands[standIdx].speciesStats.size())
                continue;

            StandGridSpeciesStat &stat = stands[standIdx].speciesStats[sidx];
            if (!stat.species)
                stat.species = sp;
            stat.treeCount++;
            stat.sumDbh += tree.dbh();
            stat.sumHeight += tree.height();
            stat.sumVolume += tree.volume();
            stat.sumBasalArea += tree.basalArea();
            stat.sumLeafArea += tree.leafArea();
            stat.sumTreeBiomass += tree.biomassStem()
                                   + tree.biomassBranch()
                                   + tree.biomassFoliage()
                                   + tree.biomassCoarseRoot()
                                   + tree.biomassFineRoot();
        }

        if (trackSnags && ru->snag()) {
            for (const DeadTree &dt : std::as_const(ru->snag()->deadTrees())) {
                if (!dt.species() || !dt.isStanding())
                    continue;
                if (!sg.coordValid(dt.x(), dt.y()))
                    continue;
                const QPoint hidx = sg.indexAt(QPointF(dt.x(), dt.y()));
                if (!hg->isIndexValid(hidx) || !hg->constValueAtIndex(hidx).isValid())
                    continue;

                const int sid = sg.constValueAtIndex(hidx);
                if (sid < 0)
                    continue;
                const int standIdx = standIndexMap.value(sid, -1);
                if (standIdx < 0)
                    continue;

                const Species *sp = dt.species();
                const int sidx = sp->index();
                if (sidx < 0 || static_cast<size_t>(sidx) >= stands[standIdx].speciesStats.size())
                    continue;

                StandGridSpeciesStat &stat = stands[standIdx].speciesStats[sidx];
                if (!stat.species)
                    stat.species = sp;
                stat.sumSnagVolume += dt.volume();
            }
        }
    }

    // Sort stands deterministically by stand_id and emit per-species rows
    std::sort(stands.begin(), stands.end(), [](const StandAgg &a, const StandAgg &b) {
        return a.standId < b.standId;
    });

    const int year = currentYear();
    std::vector<const StandGridSpeciesStat *> activeSpecies;
    activeSpecies.reserve(static_cast<size_t>(nSpecies));

    for (const StandAgg &stand : stands) {
        if (stand.stockablePixels <= 0)
            continue;

        const double area_m2 = stand.stockablePixels * cHeightPixelArea;
        const double area_ha = area_m2 / cRUArea;
        const double inv_area_ha = 1.0 / area_ha;

        activeSpecies.clear();
        for (const StandGridSpeciesStat &stat : stand.speciesStats) {
            if (!stat.species)
                continue;
            if (stat.treeCount > 0 || stat.cohortCount > 0 || stat.sumSnagVolume > 0.)
                activeSpecies.push_back(&stat);
        }
        std::sort(activeSpecies.begin(), activeSpecies.end(), [](const StandGridSpeciesStat *a, const StandGridSpeciesStat *b) {
            return a->species->id() < b->species->id();
        });

        for (const StandGridSpeciesStat *stat : activeSpecies) {
            const Species *sp = stat->species;
            const double count_ha = stat->treeCount * inv_area_ha;
            const double dbh_avg = stat->treeCount > 0 ? stat->sumDbh / stat->treeCount : 0.;
            const double height_avg = stat->treeCount > 0 ? stat->sumHeight / stat->treeCount : 0.;
            const double volume_ha = stat->sumVolume * inv_area_ha;
            const double ba_ha = stat->sumBasalArea * inv_area_ha;
            const double lai = stat->sumLeafArea / area_m2;
            const double tree_c_total = stat->sumTreeBiomass * biomassCFraction;

            double regen_c_total = 0.;
            double cohort_ba_ha = 0.;
            const double cohort_count_ha = stat->cohortCount * inv_area_ha;
            if (stat->cohortCount > 0 && stat->livingSaplings > 0.) {
                const double avg_h = stat->sumSaplingHeight / static_cast<double>(stat->cohortCount);
                const double avg_dbh = avg_h / sp->saplingGrowthParameters().hdSapling * 100.;
                const double n = stat->livingSaplings;
                const double woody_bm = sp->biomassStem(avg_dbh) + sp->biomassBranch(avg_dbh) + sp->biomassRoot(avg_dbh);
                const double foliage = sp->biomassFoliage(avg_dbh);
                const double fineroot = foliage * sp->finerootFoliageRatio();
                regen_c_total = (woody_bm + foliage + fineroot) * n * biomassCFraction;
                cohort_ba_ha = (avg_dbh / 200.) * (avg_dbh / 200.) * M_PI * n * inv_area_ha;
            }

            const double total_c_ha = (tree_c_total + regen_c_total) * inv_area_ha;
            const double snag_vol_ha = stat->sumSnagVolume * inv_area_ha;

            *this << year << stand.standId << sp->id() << area_ha
                  << count_ha << dbh_avg << height_avg << volume_ha
                  << total_c_ha << ba_ha << lai
                  << cohort_count_ha << cohort_ba_ha << snag_vol_ha;
            writeRow();
        }
    }
}
