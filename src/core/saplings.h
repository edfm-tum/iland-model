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
#ifndef SAPLINGS_H
#define SAPLINGS_H

#include "grid.h"
#include "snag.h"
#include "model.h"
#include <QRectF>
class ResourceUnitSpecies; // forward
class ResourceUnit; // forward

struct SaplingTree {
    SaplingTree() { clear(); }
    short unsigned int age;  // age of the cohort in years
    short signed int species_index; // index of the species within the resource-unit-species container
    unsigned char stress_years; // number of consecutive years that a sapling suffers from stress
    unsigned char flags; // flags, e.g. whether sapling stems from sprouting
    float height; // height of the sapling in meter
    bool is_occupied() const { return height>0.f; }
    void clear()  {  age=0; species_index=-1; stress_years=0; flags=0; height=0.f;  }
    void setSapling(const float h_m, const int age_yrs, const int species_idx) { height=h_m;
                                                                                 age=static_cast<short unsigned int>(age_yrs);
                                                                                 stress_years=0;
                                                                                 species_index=static_cast<short signed int>(species_idx); }
    // flags
    // sprouting - bit 1
    bool is_sprout() const { return flags & 1; }
    void set_sprout(const bool sprout) {if (sprout) flags |= 1; else flags &= (1 ^ 0xffffff ); }
    // browsing - bit 2
    bool is_browsed() const { return flags & 2; }
    void set_browsed(const bool browse) {if (browse) flags |= 2; else flags &= (2 ^ 0xffffff ); }
    // get resource unit species of the sapling tree
    ResourceUnitSpecies *resourceUnitSpecies(const ResourceUnit *ru) const;
    /// get species ptr for a sapling tree
    const Species* species() const { return species_index>=0 ? mSpecies[species_index] : nullptr; }

    // static setup function for lookup table (call once)
    static void setupSpeciesLookup();
private:
    static QVector<Species*> mSpecies; ///< fast lookup table for species by index
};

/// container for all saplings on a 2x2m cell.
struct alignas(64) SaplingCell {
    static constexpr int NSapCells = 5;
    enum class ECellState : uint8_t { CellInvalid=0, ///< not stockable (outside project area)
                      CellEmpty=1,   ///< the cell has no slots occupied (no saplings on the cell)
                      CellGrass=2,   ///< the cell is empty and has grass cover (see grass module)
                      CellFree=3,    ///< seedlings may establish on the cell (at least one slot occupied)
                      CellFull=4};   ///< cell is full (no establishment) (either all slots used or one slot > 1.3m)
    SaplingCell() {
        setState(ECellState::CellInvalid);
        ru_index = 0;
    }
    SaplingTree saplings[NSapCells];

    // pack into 32 bit. SaplingTree are 12 byte x 5 = 60 + 4 = 64 -> nice for cachelines
    uint32_t state_bits : 8;  // 8 bits for ECellState (Values 0-255)
    uint32_t ru_index   : 24; // 24 bits for Index (Values 0-16,777,215)

    ECellState state() const {
        return static_cast<ECellState>(state_bits);
    }
    void setState(ECellState s) {
        state_bits = static_cast<uint8_t>(s);
    }

    ResourceUnit* ru() const {
        return GlobalSettings::instance()->model()->ru(this->ru_index);
    }

    void setRuIndex(int index) {
        // Q_ASSERT(index < (1<<24));
        ru_index = index;
    }


    /// returns true if establishment is allowed for the cell
    bool hasFreeSlots() const {return state()>ECellState::CellInvalid && state()<ECellState::CellFull; }
    void checkState() { if (state()==ECellState::CellInvalid) return;
                        bool free = false;
                        bool occupied=false;
                        for (int i=0;i<NSapCells;++i) {
                            // locked for all species, if a sapling of one species >1.3m
                            if (saplings[i].height>1.3f) {setState( ECellState::CellFull ); return; }
                            occupied |= saplings[i].is_occupied();
                            // locked, if all slots are occupied.
                            if (!saplings[i].is_occupied())
                                free=true;
                        }
                        setState( free ? (occupied ? ECellState::CellFree : ECellState::CellEmpty) : ECellState::CellFull );
                      }
    /// get an index to an open slot in the cell, or -1 if all slots are occupied
    int free_index() {
        for (int i=0;i<NSapCells;++i)
            if (!saplings[i].is_occupied())
                return i;
        return -1;
    }
    /// count the number of occupied slots on the pixel
    int n_occupied() {
        int n=0;
        for (int i=0;i<NSapCells;++i)
            n+=saplings[i].is_occupied();
        return n;
    }

    /// add a sapling to this cell, return a pointer to the tree on success, or 0 otherwise
    SaplingTree *addSapling(const float h_m, const int age_yrs, const int species_idx) {
        int idx = free_index();
        if (idx==-1)
            return nullptr;
        saplings[idx].setSapling(h_m, age_yrs, species_idx);
        return &saplings[idx];
    }
    /// return the maximum height on the pixel
    float max_height() { if (state()==ECellState::CellInvalid) return 0.f;
                         float h_max = 0.f;
                         for (int i=0;i<NSapCells;++i)
                             h_max = std::max(saplings[i].height, h_max);
                         return h_max;
                       }
    bool has_new_saplings() { if (state()==ECellState::CellInvalid) return 0.f;
                        for (int i=0;i<NSapCells;++i)
                            if (saplings[i].is_occupied() && saplings[i].age<2)
                                return true;
                        return false;
    }
    /// return the sapling tree of the requested species, or 0
    SaplingTree *saplingOfSpecies(int species_index) {
        if (state()==ECellState::CellInvalid) return nullptr;
        for (int i=0;i<NSapCells;++i)
            if (saplings[i].species_index == species_index)
                return &saplings[i];
        return nullptr;
    }
};
class ResourceUnit;
class Saplings;

/** The SaplingStat class stores statistics on the resource unit x species level.
 */
class SaplingStat
{
public:
    SaplingStat() { clearStatistics(); }
    void clearStatistics(bool clear_pending_mortality = true);
    /// reset mortality and disturbance accumulators after SaplingStat::calculate() has processed them
    void clearPendingMortality();
    /// calculate statistics (and carbon flows) for the saplings of species 'species' on 'ru'.
    void calculate(const Species *species, ResourceUnit *ru);
    // actions
    void addCarbonOfDeadSapling(float dbh) { mDied++; mSumDbhDied+=dbh;  }
    /// accumulate disturbance-cleared sapling (>1.3m) carbon/nitrogen losses (aboveground to disturbance loss, belowground to soil)
    void addCarbonOfDisturbedSapling(const Species *species, double dbh, double n_repr);

    // access to statistics
    int newSaplings() const { return mAdded; }
    int newSaplingsVegetative() const { return mAddedVegetative; }
    int diedSaplings() const { return mDied; }
    int livingCohorts() const { return mLiving; } ///< get the number of cohorts
    double livingSaplings() const { return mLivingSaplings; } ///< number of individual trees in the regen layer (using Reinekes R), with h>1.3m
    double livingSaplingsSmall() const { return mLivingSmallSaplings; } ///< number of individual trees in the regen layer (using Reinekes R), no height threshold
    int recruitedSaplings() const { return mRecruited; }
    ///  returns the *represented* (Reineke's Law) number of trees (N/ha) and the mean dbh/height (cm/m)
    double livingStemNumber(const Species *species, double &rAvgDbh, double &rAvgHeight, double &rAvgAge) const;

    double averageHeight() const { return mAvgHeight; }
    double averageAge() const { return mAvgAge; }
    double averageDeltaHPot() const { return mAvgDeltaHPot; }
    double averageDeltaHRealized() const { return mAvgHRealized; }
    float leafArea() const { return mLeafArea; }
    void setLeafArea(float leaf_area){ mLeafArea = leaf_area; }
    double leafAreaIndex() const {return mLeafAreaIndex; }
    double basalArea() const { return mBasalArea; }
    // carbon and nitrogen
    const CNPair &carbonLiving() const { return mCarbonLiving; } ///< state of the living
    const CNPair &carbonGain() const { return mCarbonGain; } ///< state of the living

private:
    short int mAdded; ///< number of tree cohorts added (establishment)
    short int mAddedVegetative; ///< number of cohorts added (vegetative sprouting)
    short int mRecruited; ///< number of cohorts recruited (i.e. grown out of regeneration layer)
    int mDied; ///< number of tree cohorts died
    float mSumDbhDied; ///< running sum of dbh of died trees (used to calculate detritus)
    short int mLiving; ///< number of trees (cohorts!!!) currently in the regeneration layer
    short int mCohortsWithDbh; ///< number of cohorts that are >1.3m
    float mLivingSaplings; ///< number of individual trees in the regen layer (using Reinekes R), with h>1.3m
    float mLivingSmallSaplings; ///< number of individual trees of cohorts < 1.3m height
    float mAvgHeight; ///< average height of saplings (m)
    float mAvgAge; ///< average age of saplings (years)
    float mAvgDeltaHPot; ///< average height increment potential (m)
    float mAvgHRealized; ///< average realized height increment
    float mLeafArea; ///< total leaf area (on all pixels of the resource unit)
    float mLeafAreaIndex; ///< leaf area index (m2/m2)
    float mBasalArea; ///< basal area (m2) of saplings
    CNPair mCarbonLiving; ///< kg Carbon (kg/ru) of saplings
    CNPair mCarbonGain; ///< net growth (kg / ru) of saplings
    float mCarbonOfRecruitedTrees; ///< carbon that is added when trees >4m are created
    CNPair mDisturbanceLoss; ///< aboveground carbon/nitrogen of disturbance-cleared saplings (>1.3m) (kg/RU)
    CNPair mDisturbanceDeadWoodBG; ///< belowground coarse root C/N of disturbance-cleared saplings (kg/RU)
    CNPair mDisturbanceDeadFineBG; ///< belowground fine root C/N of disturbance-cleared saplings (kg/RU)

    friend class Saplings;

};

/// holds 2500 (2x2m) cells with a vertical light profile each
/// bins: 0: 0m - 0.5m
///       1: 0.5m - 1.3m
///       2: 1.3m   - 2m
///       3: 2m   - 4m

struct LightProfile
{
    static constexpr int N_BINS = 4;

    // Array of [CellIndex][BinIndex]
    // Stores the light availablity entering the bin
    std::array<std::array<float, N_BINS>, cPxPerHectare> light_level;
    std::array<std::array<float, N_BINS>, cPxPerHectare> lai;
    std::array<float, cPxPerHectare> lif_4m;
    std::array<float, cPxPerHectare> ground_light;

    // resource unit averages
    /// mean LAI of saplings over all cells (m2/m2, for stockable area)
    double LAI_saplings {0.};
    /// mean LAI of saplings <= 1.3m over all cells (m2/m2, for stockable area)
    double LAI_saplings_small {0.};
    /// mean LAI of understory over all cells (m2/m2, for stockable area)
    /// note: full LAI (not effective LAI for grasses)
    double LAI_understory {0.};

    /// mean psi min (weighed with understory LAI)
    double PsiMin_understory {0.};

    // Fast reset: Only clear what we accumulate (LAI).
    void reset_lai() {
        // std::memset is safe for std::array of POD (floats)
        std::memset(lai.data(), 0, sizeof(lai));
        LAI_saplings = 0.;
        LAI_saplings_small = 0.;
        LAI_understory = 0.;
        PsiMin_understory = 0.;
    }

    /// map height to internal bin
    inline int getBinIndex(float height) const {
        if (height<0.5) return 0;
        if (height<1.3) return 1;
        if (height<2.) return 2;
        return 3;
    }

    /// get the relevant relative light for height "height" and cell "cell_index"
    /// we follow gap model tradition, and count only leaf area
    /// above the bin of current height. For establishment (height = 0), it is light at ground level.
    inline float relativeLightAt(float height, int cell_index) const {

        // ground level for height = 0
        if (height == 0.)
            return ground_light[cell_index];

        int bin = getBinIndex(height);
        // return value for the bin above the focal height
        if (bin<N_BINS-1)
            return light_level[cell_index][bin];

        // for the last bin, this is effectively the light above the sapling zone
        return lif_4m[cell_index];
    }
};
class UnderstoryRU; // forward

/** The Saplings class the container for the establishment and sapling growth in iLand.
 *
*/
class Saplings
{
public:
    Saplings();
    void setup();
    void calculateInitialStatistics(const ResourceUnit *ru);
    // main functions
    void establishment(const ResourceUnit *ru, const LightProfile &profile);
    void saplingGrowth(const ResourceUnit *ru, const LightProfile &profile);

    /// run the simplified grass cover for a RU
    void simplifiedGrassCover(const ResourceUnit *ru);

    /// calculate the top height of the sapling layer
    double topHeight(const ResourceUnit *ru) const;

    /// calculate temporary very detailed light profile for a resource unit
    void calculateLightProfile(const ResourceUnit *ru, const UnderstoryRU* understory, LightProfile &profile);
    /// calculate small sapling (<=1.3m) LAI for water cycle
    double calculateSmallSaplingLAI(const ResourceUnit *ru) const;

    // access
    /// return the SaplingCell (i.e. container for the ind. saplings) for the given 2x2m coordinates
    /// if 'only_valid' is true, then 0 is returned if no living saplings are on the cell
    /// 'rRUPtr' is a pointer to a RU-ptr: if provided, a pointer to the resource unit is stored
    SaplingCell *cell(QPoint lif_coords, bool only_valid=true, ResourceUnit **rRUPtr=nullptr);

    /// return the cell_index and resource unit for a given coordinate (lif_coords)
    /// if rRUPtr is not null, it is used as the RU (saves some logic)
    /// returns the index, or -1 if not valid
    int cell_index(QPoint lif_coords, ResourceUnit **rRUPtr=nullptr);

    /// return the metric coordinates of a given cell
    /// at resource unit `ru` and at the internal index `cell_index`
    static QPointF coordOfCell(const ResourceUnit *ru, int cell_index);

    /// return the LIF coordinates/indices of a given cell
    /// at resource unit `ru` and at the internal index `cell_index`
    static QPoint coordOfCellLIF(const ResourceUnit *ru, int cell_index);

    /// Fate of cleared sapling biomass in clearSaplings():
    /// - ClearToSoil: dead sapling biomass enters soil detritus (wind uprooting, management clearing, resprouting)
    /// - ClearDisturbance: aboveground (>1.3m) enters Snag::mTotalToDisturbance, belowground enters soil (fire)
    /// - ClearSilent: clear slots without carbon accounting (initialization, snapshot load, full reset)
    enum ClearMode { ClearToSoil, ClearDisturbance, ClearSilent };

    /// clear/kill all saplings within the rectangle given by 'rectangle' using 'mode' to route carbon.
    void clearSaplings(const QRectF &rectangle, ClearMode mode, bool resprout);
    /// clear all saplings on a given cell 's' using 'mode' to route carbon.
    void clearSaplings(SaplingCell *s, ResourceUnit *ru, ClearMode mode, bool resprout);
    /// clear all saplings, biomass is removed (not routed to the soil layer)
    void clearAllSaplings();
    /// kill a single sapling cohort and route its carbon to soil detritus (SaplingStat::addCarbonOfDeadSapling)
    static void killSapling(SaplingTree &sapling, const ResourceUnit *ru);

    /// add saplings by plantings within the (metric) rectangle. Fill cells with trees of given species/height/age
    int addSaplings(const QRectF &rectangle, QString species, double height, int age);

    /// generate vegetative offspring from the tree 't' (sprouts)
    int addSprout(const Tree *t, bool tree_is_removed);

    // helpers
    /// used detailed light calculations to provide a grid of relative light at height height_at
    /// rGrid needs to be a grid with 2m resolution and is filled
    void generateLightMap(float height_at, Grid<float> &rGrid);

    static void setRecruitmentVariation(const double variation) { mRecruitmentVariation = variation; }
    static void updateBrowsingPressure();



private:
    bool growSapling(const ResourceUnit *ru, const LightProfile &profile, SaplingCell &scell, SaplingTree &tree, int isc);
    void vegetativeSprouting(const Species *species, SaplingCell &scell, QPoint tree_pos);
    static double mRecruitmentVariation;
    static double mBrowsingPressure;
};


/** SaplingCellRunner is a helper class to access all SaplingCell that
 * are located on a given "stand" (in the stand grid)
  */
class MapGrid; // forward
class SaplingCellRunner
{
public:
    /// create a runner for a single stand
    SaplingCellRunner(const int stand_id, const MapGrid *stand_grid=nullptr);
    ~SaplingCellRunner();
    SaplingCell *next(); ///< get next cell and advance the pointer
    ResourceUnit *ru() const { return mRU; }
    QPointF currentCoord() const;
private:
    GridRunner<float> *mRunner;
    ResourceUnit *mRU;
    const MapGrid *mStandGrid;
    int mStandId;
};

#endif // SAPLINGS_H
