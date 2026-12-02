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

#ifndef STANDLOADER_H
#define STANDLOADER_H

#include <QtCore/QHash>
#include <QtCore/QPoint>
#include <QtCore/QString>
#include <QtCore/QVector>
#include <cstdint>
#include <memory>
#include <vector>

#include "csvfile.h"
#include "standinitgrids.h"

class Model;
class ResourceUnit;
class RandomCustomPDF;
class Species;
class MapGrid;
class Expression;
class XmlHelper;

class StandLoader
{
public:
    explicit StandLoader(Model *model);
    ~StandLoader();
    /// define a stand grid externally
    void setMap(const MapGrid *map) { mCurrentMap = map; }
    /// set a constraining height grid (10m resolution)
    void setInitHeightGrid(const MapGrid *height_grid);
    /// set a floating-point constraining height grid directly (takes ownership)
    void setInitHeightGrid(std::unique_ptr<InitHeightGrid> height_grid, const QString &fitFormula = QString());
    /// set an RS species grid directly (takes ownership)
    void setInitSpeciesGrid(std::unique_ptr<InitSpeciesGrid> species_grid,
                            const QString &canopyFormula = QString(),
                            bool normalizeOrphans = true,
                            double speciesWeight = 0.98);
    /// configure sapling placement parameters (for programmatic/test setup)
    void setSaplingOptions(const QString &lightFormula, double seedSourceWeight, double maxRepresentedStems);
    /// force legacy BA-sorted rejection sampling when heightGrid is enabled (ignored if speciesGrid is active)
    void setHeightGridLegacyMode(bool legacy) { mHeightGridLegacyMode = legacy; }

    /// main function of stand initialization
    /// the function loads - depending on the XML project file - inits for a single resource unit, for polygons or a snapshot from a database.
    void processInit();
    /// this function is called *after* the init and after initial LIF-calculations.
    void processAfterInit();

    /// load a single tree file (picus or iland style). return number of trees loaded.
    int loadPicusFile(const QString &fileName, ResourceUnit *ru=nullptr, int stand_id=-1);
    /// load a tree distribution based on dbh classes. return number of trees loaded.
    int loadiLandFile(const QString &fileName, ResourceUnit *ru=nullptr, int stand_id=0);

    /// worker function to load a file containing single trees
    int loadSingleTreeList(QStringList content, ResourceUnit*ru_offset = nullptr, int stand_id=-1, const QString &fileName="");
    /// worker function to load a file containing rows with dbhclasses
    int loadDistributionList(const QStringList &content, ResourceUnit *ru = nullptr, int stand_id=0, const QString &fileName="");
    // load regeneration in stands
    int loadSaplings(const QString &content, int stand_id, const QString &fileName=QString());
    // load regen in stand but consider also the light conditions on the ground
    int loadSaplingsLIF(int stand_id, const CSVFile &init, int low_index, int high_index);
    /// load individual standing and lying dead trees per stand from a CSV table
    int loadDeadTrees(const CSVFile &init, const QString &fileName=QString());

private:
    struct InitFileItem
    {
        Species *species;
        double count;
        double dbh_from, dbh_to;
        double hd;
        int age;
        double density;
    };

    struct PlacedTree
    {
        ResourceUnit *ru;
        Species *species;
        QPoint lifPos;
        float dbh;
        float height;
        int age;
    };

    struct ItemInitStats
    {
        QString speciesId;
        int count = 0;
        double sumTreeH = 0.0;
        double sumPxHMax = 0.0;
        int nPxHMax = 0;
        double sumWH = 0.0;
        double sumWS = 0.0;
        double sumRawSp = 0.0;
        double sumWStock = 0.0;
        double sumLoad = 0.0;
        int heightFallbacks = 0;
        int canopyTrees = 0;
        int exactMatch = 0;
        int similarMatch = 0;
        int mismatch = 0;
    };

    struct StandInitStats
    {
        double areaHa = 0.0;
        int pixels = 0;
        int trees = 0;
        int canopyTrees = 0;
        int exactMatch = 0;
        int similarMatch = 0;
        int mismatch = 0;
        int heightFallbacks = 0;
        double meanLoad = 0.0;
        double maxLoad = 0.0;
        double stockingCap = 0.0;
        double meanRsHMax = 0.0;
        double maxRsHMax = 0.0;
        int nRsHMax = 0;
        double sumWH = 0.0;
        double sumWS = 0.0;
        double sumWStock = 0.0;
    };

    struct StandTreeJob
    {
        int standId = 0;
        const QVector<InitFileItem> *items = nullptr;
        uint32_t seed = 0;
        QVector<PlacedTree> placedTrees;
        float standTopHeight = 0.f;
        StandInitStats stats;
        QVector<ItemInitStats> itemStats;
    };

    struct SaplingStandJob
    {
        int standId = 0;
        const CSVFile *init = nullptr;
        QVector<int> rows;
        uint32_t seed = 0;
        double totalTarget = 0.0;
        int cohortsAdded = 0;
    };

    /// load tree initialization from a file. return number of trees loaded.
    int loadInitFile(const QString &fileName, const QString &type, int stand_id=0, ResourceUnit *ru=nullptr);
    void executeiLandInit(ResourceUnit *ru); ///< shuffle tree positions
    void executeiLandInitStand(int stand_id); ///< shuffle tree positions
    void copyTrees(); ///< helper function to quickly fill up the landscape by copying trees
    void evaluateDebugTrees(); ///< set debug-flag for trees by evaluating the param-value expression "debug_tree"
    int parseInitFile(const QStringList &content, const QString &fileName, ResourceUnit *ru=nullptr); ///< creates a list of InitFileItems from the init files' content

    void prepareTreeExpressions();
    void prepareLegacyPdfCdf();
    void prepareSaplingOptions(const XmlHelper *xmlOpt = nullptr);
    void processSaplingFile(const XmlHelper &xml);
    void processDeadTreeFile(const XmlHelper &xml);
    void computeStandTreesWeighted(StandTreeJob &job) const;
    void computeStandTreesLegacy(StandTreeJob &job) const;
    void commitPlacedTrees(const QVector<StandTreeJob> &jobs);
    void computeStandSaplings(SaplingStandJob &job) const;

    Model *mModel;
    RandomCustomPDF *mRandom;
    std::vector<double> mLegacyPdfCdf;
    QVector<InitFileItem> mInitItems;
    QHash<int, QVector<InitFileItem> > mStandInitItems;
    const MapGrid *mCurrentMap;
    std::unique_ptr<InitHeightGrid> mInitHeightGrid; ///< 10m float canopy height constraint grid
    std::unique_ptr<InitSpeciesGrid> mInitSpeciesGrid; ///< 10m RS species grid + affinity matrix
    std::unique_ptr<Expression> mHeightGridResponse; ///< suitability as f(h / h_max)
    std::unique_ptr<Expression> mCanopyWeightResponse; ///< canopy visibility alpha(r) in [0..1]
    std::unique_ptr<Expression> mSaplingLightResponse; ///< sapling suitability as f(lightResponse)
    AdultSpeciesGrid mAdultSpeciesGrid; ///< 10m adult species bitmask for sapling seed proximity
    QHash<int, float> mStandTopHeights; ///< per-stand dominant height from tree init
    int mHeightGridTries; ///< legacy maxTries kept for backward-compat path
    bool mHeightGridLegacyMode;
    double mStockingCap;
    bool mNormalizeOrphanClasses;
    double mSpeciesWeight;
    double mSaplingSeedWeight;
    double mSaplingMaxReprStems;
    bool mSaplingOptionsReady;
};

#endif // STANDLOADER_H
