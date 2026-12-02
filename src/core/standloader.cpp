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
#include "global.h"
#include "standloader.h"

#include <QElapsedTimer>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <random>
#include <utility>

#include "deadtree.h"
#include "grid.h"
#include "model.h"
#include "resourceunit.h"
#include "resourceunitspecies.h"
#include "saplings.h"
#include "snag.h"
#include "soil.h"
#include "speciesset.h"
#include "species.h"
#include "threadrunner.h"

#include "helper.h"
#include "random.h"
#include "expression.h"
#include "expressionwrapper.h"
#include "environment.h"
#include "csvfile.h"
#include "mapgrid.h"
#include "snapshot.h"
#include "grasscover.h"

/** @class StandLoader
    @ingroup tools
    loads (initializes) trees for a "stand" from various sources.
    StandLoader initializes trees on the landscape. It reads (usually) from text files, creates the
    trees and distributes the trees on the landscape (on the ResourceUnit or on a stand defined by a grid).

    See https://iland-model.org/initialize+trees
  */
// provide a mapping between "Picus"-style and "iLand"-style species Ids
static QVector<int> picusSpeciesIds = QVector<int>() << 0 << 1 << 17;
static QStringList iLandSpeciesIds = QStringList() << "piab" << "piab" << "fasy";

static void validateSaplingInitColumns(const CSVFile &init)
{
    const int ispecies = init.columnIndex("species");
    const int icount = init.columnIndex("count");
    const int iheight = init.columnIndex("height");
    const int iheightfrom = init.columnIndex("height_from");
    const int iheightto = init.columnIndex("height_to");
    const bool validSingleHeight = (iheight != -1 && iheightfrom == -1 && iheightto == -1);
    const bool validHeightRange = (iheight == -1 && iheightfrom != -1 && iheightto != -1);
    if (!validSingleHeight && !validHeightRange)
        throw IException("Error while loading saplings: height not correctly provided. Use either 'height' or 'height_from' and 'height_to'.");
    if (ispecies == -1 || icount == -1)
        throw IException("Error while loading saplings: columns 'species' or 'count' are missing!!");
}

namespace {

// evenlist / unevenlist: tentative order of pixel-indices (within a 5x5 grid) used as tree positions.
// e.g. 12 = centerpixel, 0: upper left corner, ...
const int evenlist[25] = { 12, 6, 18, 16, 8, 22, 2, 10, 14, 0, 24, 20, 4,
                           1, 13, 15, 19, 21, 3, 7, 11, 17, 23, 5, 9 };
const int unevenlist[25] = { 11, 13, 7, 17, 1, 19, 5, 21, 9, 23, 3, 15,
                             6, 18, 2, 10, 4, 24, 12, 0, 8, 14, 20, 22, 16 };

struct SInitPixel
{
    double basal_area;          // accumulated basal area
    QPoint pixelOffset;         // location of the pixel (10m)
    ResourceUnit *resource_unit;// pointer to the resource unit the pixel belongs to
    float h_max;                // predefined canopy height (m, <0 = NoData)
    bool locked;                // pixel is dedicated to a single species
    SInitPixel() : basal_area(0.), resource_unit(nullptr), h_max(-1.f), locked(false) {}
};

bool sortPairLessThan(const QPair<int, double> &s1, const QPair<int, double> &s2)
{
    return s1.second < s2.second;
}

bool sortInitPixelLessThan(const SInitPixel &s1, const SInitPixel &s2)
{
    return s1.basal_area < s2.basal_area;
}

bool sortInitPixelUnlocked(const SInitPixel &s1, const SInitPixel &s2)
{
    return !s1.locked && s2.locked;
}

struct PreGenTree
{
    Species *species = nullptr;
    int itemIdx = 0;
    int localSpIdx = 0;
    float dbh = 0.f;
    float height = 0.f;
    int age = 0;
    double density = 0.0;
    double reinekeLoad = 0.0;
};

struct BinGroupKey
{
    int localSpIdx = 0;
    double density = 0.0;
    bool operator==(const BinGroupKey &other) const
    {
        return localSpIdx == other.localSpIdx && std::abs(density - other.density) < 1e-9;
    }
};

inline double sampleUniform01(std::mt19937 &rng)
{
    return std::uniform_real_distribution<double>(0.0, 1.0)(rng);
}

inline int sampleSubPixelIndex(int cellTreeCount, int &seqIdx, unsigned int &bits, std::mt19937 &rng)
{
    // for large number of trees: just walk along the sequence
    if (cellTreeCount > 18) {
        seqIdx = (seqIdx + 1) % 25;
        return seqIdx;
    }
    int stop = 1000;
    int index = 0;
    do {
        // sample an index ( rnd()^2 -> 50% chance for an the first 7 slots )
        double r = sampleUniform01(rng);
        index = limit(static_cast<int>(25 * r * r), 0, 24);
    } while (isBitSet(bits, index) && stop--);
    if (!stop)
        qDebug() << "executeiLandInit: found no free bit.";
    setBit(bits, index, true);
    return index;
}

} // namespace

StandLoader::StandLoader(Model *model)
    : mModel(model),
      mRandom(nullptr),
      mCurrentMap(nullptr),
      mHeightGridTries(10),
      mHeightGridLegacyMode(false),
      mStockingCap(1.2),
      mNormalizeOrphanClasses(true),
      mSpeciesWeight(0.98),
      mSaplingSeedWeight(0.45),
      mSaplingMaxReprStems(10000.0),
      mSaplingOptionsReady(false)
{
}

StandLoader::~StandLoader()
{
    delete mRandom;
}

void StandLoader::setInitHeightGrid(const MapGrid *height_grid)
{
    if (!height_grid || !height_grid->isValid()) {
        mInitHeightGrid.reset();
        return;
    }
    auto grid = std::make_unique<InitHeightGrid>();
    if (!grid->loadFromMapGrid(*height_grid))
        return;
    mInitHeightGrid = std::move(grid);
    if (!mHeightGridResponse) {
        mHeightGridResponse = std::make_unique<Expression>(QStringLiteral("polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)"));
        prepareTreeExpressions();
    }
}

void StandLoader::setInitHeightGrid(std::unique_ptr<InitHeightGrid> height_grid, const QString &fitFormula)
{
    mInitHeightGrid = std::move(height_grid);
    QString exprStr = fitFormula.isEmpty() ? QStringLiteral("polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)") : fitFormula;
    mHeightGridResponse = std::make_unique<Expression>(exprStr);
    prepareTreeExpressions();
}

void StandLoader::setInitSpeciesGrid(std::unique_ptr<InitSpeciesGrid> species_grid,
                                     const QString &canopyFormula,
                                     bool normalizeOrphans,
                                     double speciesWeight)
{
    mInitSpeciesGrid = std::move(species_grid);
    mNormalizeOrphanClasses = normalizeOrphans;
    mSpeciesWeight = std::clamp(speciesWeight, 0.0, 1.0);
    QString exprStr = canopyFormula.isEmpty() ? QStringLiteral("polygon(x, 0.3,0, 0.7,1)") : canopyFormula;
    mCanopyWeightResponse = std::make_unique<Expression>(exprStr);
    prepareTreeExpressions();
}

void StandLoader::setSaplingOptions(const QString &lightFormula, double seedSourceWeight, double maxRepresentedStems)
{
    if (lightFormula.trimmed().isEmpty()) {
        mSaplingLightResponse.reset();
    } else {
        mSaplingLightResponse = std::make_unique<Expression>(lightFormula.trimmed());
        mSaplingLightResponse->setStrict(false);
        mSaplingLightResponse->parse();
        mSaplingLightResponse->linearize(0., 1.);
        mSaplingLightResponse->calculate(0.);
    }
    mSaplingSeedWeight = std::clamp(seedSourceWeight, 0.0, 1.0);
    mSaplingMaxReprStems = std::max(0.0, maxRepresentedStems);

    if (mModel && mModel->speciesSet()) {
        SpeciesSet *set = mModel->speciesSet();
        set->lightResponse(0.5, 1.0);
        set->lightResponse(0.5, 5.0);
        set->LRIcorrection(0.5, 0.5);
    }
    mSaplingOptionsReady = true;
}

void StandLoader::prepareTreeExpressions()
{
    if (mHeightGridResponse) {
        mHeightGridResponse->setStrict(false);
        mHeightGridResponse->parse();
        mHeightGridResponse->linearize(0., 2.);
        mHeightGridResponse->calculate(0.);
    }
    if (mCanopyWeightResponse) {
        mCanopyWeightResponse->setStrict(false);
        mCanopyWeightResponse->parse();
        mCanopyWeightResponse->linearize(0., 1.5);
        mCanopyWeightResponse->calculate(0.);
    }
}

void StandLoader::prepareLegacyPdfCdf()
{
    mLegacyPdfCdf.resize(100);
    if (!mRandom) {
        for (int k = 0; k < 100; ++k)
            mLegacyPdfCdf[static_cast<size_t>(k)] = (k + 1) * 0.01;
        return;
    }
    for (int k = 0; k < 100; ++k) {
        mLegacyPdfCdf[static_cast<size_t>(k)] = mRandom->getProbOfRange(0.0, (k + 1) * 0.01);
    }
    mLegacyPdfCdf[99] = 1.0;
}

void StandLoader::prepareSaplingOptions(const XmlHelper *xmlOpt)
{
    if (mSaplingOptionsReady)
        return;

    XmlHelper localXml(GlobalSettings::instance()->settings().node("model.initialization"));
    const XmlHelper &xml = xmlOpt ? *xmlOpt : localXml;

    QString lightFormula = QStringLiteral("polygon(x, 0,0.05, 0.1,0.7, 0.4,1)");
    if (xml.hasNode("saplings.lightFormula")) {
        lightFormula = xml.node("saplings.lightFormula").text().trimmed();
    }
    double seedWeight = xml.valueDouble("saplings.seedSourceWeight", 0.45, false);
    double maxStems = xml.valueDouble("saplings.maxRepresentedStems", 10000.0, false);

    setSaplingOptions(lightFormula, seedWeight, maxStems);
}

void StandLoader::copyTrees()
{
    // we assume that all stands are equal, so we simply COPY the trees and modify them afterwards
    const Grid<ResourceUnit*> &ruGrid=mModel->RUgrid();
    ResourceUnit **p = ruGrid.begin();
    if (!p)
        throw IException("Standloader: invalid resource unit pointer!");
    ++p; // skip the first...
    const QVector<Tree> &tocopy = mModel->ru()->trees();
    for (; p!=ruGrid.end(); ++p) {
        QRectF rect = (*p)->boundingBox();
        for (const Tree& tree : tocopy) {
            Tree &newtree = (*p)->newTree();
            newtree = tree; // copy tree data...
            newtree.setPosition(tree.position()+rect.topLeft());
            newtree.setRU(*p);
            newtree.setNewId();
        }
    }
    if (logLevelInfo()) qDebug() << Tree::statCreated() << "trees loaded / copied.";
}

/** main routine of the stand setup.
*/
void StandLoader::processInit()
{
    GlobalSettings *g = GlobalSettings::instance();
    XmlHelper xml(g->settings().node("model.initialization"));

    QString copy_mode = xml.value("mode", "copy");
    QString type = xml.value("type", "");
    QString fileName = xml.value("file", "");

    bool height_grid_enabled = xml.valueBool("heightGrid.enabled", false);
    mHeightGridTries = xml.valueInt("heightGrid.maxTries", 10, false);
    mHeightGridLegacyMode = xml.valueBool("heightGrid.legacyMode", false, false);
    mStockingCap = xml.valueDouble("stockingCap", 1.2, false);
    mSpeciesWeight = 0.98;
    mInitHeightGrid.reset();
    mInitSpeciesGrid.reset();
    mHeightGridResponse.reset();
    mCanopyWeightResponse.reset();
    mStandTopHeights.clear();

    if (height_grid_enabled) {
        QString init_height_grid_file = g->path(xml.value("heightGrid.fileName"), "init");
        qDebug() << "initialization: using predefined tree heights map" << init_height_grid_file;

        auto height_grid = std::make_unique<InitHeightGrid>();
        if (!height_grid->loadFromFile(init_height_grid_file) || !height_grid->isValid()) {
            throw IException(QString("Error when loading grid with tree heights for stand initalization: file %1 not found or not valid.").arg(init_height_grid_file));
        }
        mInitHeightGrid = std::move(height_grid);

        QString expr = xml.value("heightGrid.fitFormula", "polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)");
        mHeightGridResponse = std::make_unique<Expression>(expr);
    }

    bool species_grid_enabled = xml.valueBool("speciesGrid.enabled", false, false);
    if (species_grid_enabled) {
        QString sp_grid_file_raw = xml.value("speciesGrid.fileName", "", false);
        QString sp_map_file_raw = xml.value("speciesGrid.mappingFileName", "", false);
        if (sp_grid_file_raw.isEmpty() || sp_map_file_raw.isEmpty()) {
            throw IException("Stand-Initialization: speciesGrid.enabled is true, but speciesGrid.fileName or speciesGrid.mappingFileName is empty.");
        }
        QString sp_grid_file = g->path(sp_grid_file_raw, "init");
        QString sp_map_file = g->path(sp_map_file_raw, "init");
        qDebug() << "initialization: using RS species map" << sp_grid_file << "with mapping" << sp_map_file;

        auto sp_grid = std::make_unique<InitSpeciesGrid>();
        sp_grid->loadMapping(sp_map_file, g->model()->speciesSet());
        if (!sp_grid->loadRaster(sp_grid_file) || !sp_grid->isValid()) {
            throw IException(QString("Error when loading species grid for stand initialization: file %1 not found or not valid.").arg(sp_grid_file));
        }
        mInitSpeciesGrid = std::move(sp_grid);

        QString canopyExpr = xml.value("speciesGrid.canopyWeightFormula", "polygon(x, 0.3,0, 0.7,1)", false);
        mCanopyWeightResponse = std::make_unique<Expression>(canopyExpr);
        mNormalizeOrphanClasses = xml.valueBool("speciesGrid.normalizeOrphanClasses", true, false);
        mSpeciesWeight = std::clamp(xml.valueDouble("speciesGrid.weight", 0.98, false), 0.0, 1.0);
    }

    if (mHeightGridLegacyMode && mInitSpeciesGrid)
        qWarning() << "Stand-Initialization: heightGrid.legacyMode is ignored when speciesGrid.enabled is true.";

    prepareTreeExpressions();

    if (g->model()->heightGrid() && g->model()->speciesSet()) {
        mAdultSpeciesGrid.setup(g->model()->heightGrid()->metricRect(),
                                g->model()->heightGrid()->cellsize(),
                                g->model()->speciesSet()->count());
    }

    Tree::resetStatistics();

    // one global init-file for the whole area:
    if (copy_mode == "single") {
        loadInitFile(fileName, type);
        evaluateDebugTrees();
        return;
    }

    // call a single tree init for each resource unit
    if (copy_mode == "unit") {
        for (const ResourceUnit *const_ru : g->model()->ruList()) {
            ResourceUnit *ru = const_cast<ResourceUnit*>(const_ru);
            // set environment
            g->model()->environment()->setPosition(ru->boundingBox().center());
            type = xml.value("type", "");
            fileName = xml.value("file", "");
            if (fileName.isEmpty())
                continue;
            loadInitFile(fileName, type, 0, ru);
            if (logLevelInfo()) qDebug() << "loaded" << fileName << "on" << ru->boundingBox() << "," << ru->trees().count() << "trees.";
        }
        evaluateDebugTrees();
        return;
    }

    // map-modus: load a init file for each "polygon" in the standgrid
    if (copy_mode == "map") {
        if (!g->model()->standGrid() || !g->model()->standGrid()->isValid())
            throw IException(QString("Stand-Initialization: model.initialization.mode is 'map' but there is no valid stand grid defined (model.world.standGrid)"));
        QString map_file_name = g->path(xml.value("mapFileName"), "init");

        CSVFile map_file(map_file_name);
        if (map_file.rowCount() == 0)
            throw IException(QString("Stand-Initialization: the map file %1 is empty or missing!").arg(map_file_name));
        int ikey = map_file.columnIndex("id");
        int ivalue = map_file.columnIndex("filename");
        if (ikey < 0 || ivalue < 0)
            throw IException(QString("Stand-Initialization: the map file %1 does not contain the mandatory columns 'id' and 'filename'!").arg(map_file_name));
        QString file_name;
        for (int i = 0; i < map_file.rowCount(); i++) {
            int key = map_file.value(i, ikey).toInt();
            if (key > 0) {
                file_name = map_file.value(i, ivalue).toString();
                if (logLevelInfo()) qDebug() << "loading" << file_name << "for grid id" << key;
                if (!file_name.isEmpty())
                    loadInitFile(file_name, type, key, nullptr);
            }
        }
        evaluateDebugTrees();
        return;
    }

    // standgrid mode: load one large init file
    if (copy_mode == "standgrid") {
        if (fileName.isEmpty()) {
            qDebug() << "Stand initialization: no file specifed, starting with bare ground.";
            return;
        }
        fileName = g->path(fileName, "init");

        if (!QFile::exists(fileName))
            throw IException(QString("load-ini-file: file '%1' does not exist.").arg(fileName));
        QStringList content = Helper::loadTextFileLines(fileName);
        parseInitFile(content, fileName);

        // setup the random distribution
        QString density_func = xml.value("randomFunction", "1-x^2");
        if (logLevelInfo()) qDebug() << "density function:" << density_func;
        if (!mRandom || (mRandom->densityFunction() != density_func)) {
            delete mRandom;
            mRandom = new RandomCustomPDF(density_func);
            if (logLevelInfo()) qDebug() << "new probabilty density function:" << density_func;
        }
        prepareLegacyPdfCdf();

        if (mStandInitItems.isEmpty()) {
            qDebug() << "Initialize trees ('standgrid'-mode): no items to process (empty landscape)(no 'stand_id' column present?).";
            return;
        }

        QElapsedTimer timer;
        timer.start();

        QList<int> standIds = mStandInitItems.keys();
        std::sort(standIds.begin(), standIds.end());

        const uint32_t masterSeed = static_cast<uint32_t>(RandomGenerator::randInt());
        QVector<StandTreeJob> jobs(standIds.size());
        QVector<StandTreeJob*> jobPtrs(standIds.size());
        for (int i = 0; i < standIds.size(); ++i) {
            jobs[i].standId = standIds[i];
            jobs[i].items = &mStandInitItems[standIds[i]];
            jobs[i].seed = StandInitMath::mixStandSeed(masterSeed, standIds[i]);
            jobPtrs[i] = &jobs[i];
        }

        const bool useWeighted = (mInitSpeciesGrid != nullptr) || (mInitHeightGrid != nullptr && !mHeightGridLegacyMode);
        auto worker = [this, useWeighted](StandTreeJob *job) {
            try {
                bool hasDensityGt1 = false;
                if (!mInitSpeciesGrid) {
                    for (const InitFileItem &it : *job->items) {
                        if (it.density > 1.0) {
                            hasDensityGt1 = true;
                            break;
                        }
                    }
                }
                if (useWeighted && !hasDensityGt1)
                    computeStandTreesWeighted(*job);
                else
                    computeStandTreesLegacy(*job);
            } catch (const IException &e) {
                mModel->threadExec().throwError(e.message());
            }
        };

        const_cast<ThreadRunner&>(mModel->threadExec()).clearErrors();
        mModel->threadExec().run(worker, jobPtrs, false);
        const_cast<ThreadRunner&>(mModel->threadExec()).checkErrors();

        commitPlacedTrees(jobs);

        StandInitStats totalStats;
        for (const StandTreeJob &j : std::as_const(jobs)) {
            totalStats.trees += j.stats.trees;
            totalStats.canopyTrees += j.stats.canopyTrees;
            totalStats.exactMatch += j.stats.exactMatch;
            totalStats.similarMatch += j.stats.similarMatch;
            totalStats.mismatch += j.stats.mismatch;
            totalStats.heightFallbacks += j.stats.heightFallbacks;
        }

        if (mInitHeightGrid || mInitSpeciesGrid) {
            QString extra;
            if (mInitSpeciesGrid && totalStats.canopyTrees > 0) {
                const double denom = static_cast<double>(totalStats.canopyTrees);
                extra += QString(", canopy species match: %1% exact, %2% similar, %3% mismatch")
                             .arg(100.0 * totalStats.exactMatch / denom, 0, 'f', 1)
                             .arg(100.0 * totalStats.similarMatch / denom, 0, 'f', 1)
                             .arg(100.0 * totalStats.mismatch / denom, 0, 'f', 1);
            }
            if (mInitHeightGrid && totalStats.trees > 0) {
                extra += QString(", height fallbacks: %1 (%2%)")
                             .arg(totalStats.heightFallbacks)
                             .arg(100.0 * totalStats.heightFallbacks / totalStats.trees, 0, 'f', 1);
            }
            qInfo().noquote() << QString("Stand initialization: %1 stands, %2 trees placed in %3 ms%4.")
                                     .arg(jobs.size())
                                     .arg(totalStats.trees)
                                     .arg(timer.elapsed())
                                     .arg(extra);
            if (logLevelDebug()) {
                for (const StandTreeJob &j : std::as_const(jobs)) {
                    if (j.stats.trees <= 0 || j.stats.pixels <= 0)
                        continue;
                    const double nTr = static_cast<double>(j.stats.trees);
                    QString sMatch;
                    if (mInitSpeciesGrid && j.stats.canopyTrees > 0) {
                        const double cd = static_cast<double>(j.stats.canopyTrees);
                        sMatch = QString(", spMatch=%1%/%2%/%3%")
                                     .arg(100.0 * j.stats.exactMatch / cd, 0, 'f', 1)
                                     .arg(100.0 * j.stats.similarMatch / cd, 0, 'f', 1)
                                     .arg(100.0 * j.stats.mismatch / cd, 0, 'f', 1);
                    }
                    QString rsHStr = (j.stats.nRsHMax > 0)
                                         ? QString("%1m (max %2m)").arg(j.stats.meanRsHMax, 0, 'f', 1).arg(j.stats.maxRsHMax, 0, 'f', 1)
                                         : QStringLiteral("none");
                    qDebug().noquote() << QString("[Stand %1] area=%2ha (%3px), trees=%4, hTop=%5m, rsH=%6, load=%7 (max %8, cap %9), avg(wH=%10, wS=%11, wSt=%12)%13, fb=%14 (%15%)")
                                              .arg(j.standId)
                                              .arg(j.stats.areaHa, 0, 'f', 2)
                                              .arg(j.stats.pixels)
                                              .arg(j.stats.trees)
                                              .arg(j.standTopHeight, 0, 'f', 1)
                                              .arg(rsHStr)
                                              .arg(j.stats.meanLoad, 0, 'f', 2)
                                              .arg(j.stats.maxLoad, 0, 'f', 2)
                                              .arg(j.stats.stockingCap, 0, 'f', 2)
                                              .arg(j.stats.sumWH / nTr, 0, 'f', 3)
                                              .arg(j.stats.sumWS / nTr, 0, 'f', 3)
                                              .arg(j.stats.sumWStock / nTr, 0, 'f', 3)
                                              .arg(sMatch)
                                              .arg(j.stats.heightFallbacks)
                                              .arg(100.0 * j.stats.heightFallbacks / nTr, 0, 'f', 1);

                    for (const ItemInitStats &it : j.itemStats) {
                        if (it.count <= 0)
                            continue;
                        const double cnt = static_cast<double>(it.count);
                        QString pxHStr = (it.nPxHMax > 0)
                                             ? QString("%1m").arg(it.sumPxHMax / it.nPxHMax, 0, 'f', 1)
                                             : QStringLiteral("na");
                        QString itSp;
                        if (mInitSpeciesGrid && it.canopyTrees > 0) {
                            const double cd = static_cast<double>(it.canopyTrees);
                            itSp = QString(", sp=%1/%2/%3%")
                                       .arg(100.0 * it.exactMatch / cd, 0, 'f', 0)
                                       .arg(100.0 * it.similarMatch / cd, 0, 'f', 0)
                                       .arg(100.0 * it.mismatch / cd, 0, 'f', 0);
                        }
                        qDebug().noquote() << QString("  [%1] %2 n=%3 h=%4m -> pxH=%5 | avg(wH=%6, wS=%7, raw=%8, wSt=%9) load=%10 | fb=%11%12")
                                                  .arg(j.standId)
                                                  .arg(it.speciesId)
                                                  .arg(it.count)
                                                  .arg(it.sumTreeH / cnt, 0, 'f', 1)
                                                  .arg(pxHStr)
                                                  .arg(it.sumWH / cnt, 0, 'f', 3)
                                                  .arg(it.sumWS / cnt, 0, 'f', 3)
                                                  .arg(it.sumRawSp / cnt, 0, 'f', 2)
                                                  .arg(it.sumWStock / cnt, 0, 'f', 3)
                                                  .arg(it.sumLoad / cnt, 0, 'f', 2)
                                                  .arg(it.heightFallbacks)
                                                  .arg(itSp);
                    }
                }
            }
        } else {
            qDebug() << "finished setup of trees:" << totalStats.trees << "trees in" << jobs.size()
                     << "stands (" << timer.elapsed() << "ms).";
        }

        evaluateDebugTrees();
        return;
    }

    if (copy_mode == "snapshot") {
        // load a snapshot from a file
        g->model()->setCurrentTask("loading snapshot database");
        Snapshot shot;

        QString input_db = g->path(fileName);
        shot.loadSnapshot(input_db);
        return;
    }
    throw IException("StandLoader::processInit: invalid initalization.mode!");
}

void StandLoader::processAfterInit()
{
    XmlHelper xml(GlobalSettings::instance()->settings().node("model.initialization"));

    QString mode = xml.value("mode", "copy");
    if (mode == "standgrid" || mode == "unit" || mode == "map" || mode == "single") {
        processSaplingFile(xml);
        processDeadTreeFile(xml);
    }
}

void StandLoader::processSaplingFile(const XmlHelper &xml)
{
    // load a file with saplings per polygon
    QString filename = xml.value("saplingFile", "");
    if (filename.isEmpty())
        return;
    const MapGrid *sg = mCurrentMap ? mCurrentMap : GlobalSettings::instance()->model()->standGrid();
    if (!sg || !sg->isValid())
        throw IException("Sapling-Init: 'model.initialization.saplingFile' requires an enabled and valid stand grid (model.world.standGrid).");
    filename = GlobalSettings::instance()->path(filename, "init");
    if (!QFile::exists(filename))
        throw IException(QString("load-sapling-ini-file: file '%1' does not exist.").arg(filename));

    CSVFile init_file(filename);
    int istandid = init_file.columnIndex("stand_id");
    if (istandid == -1)
        throw IException("Sapling-Init: the init file contains no 'stand_id' column.");

    prepareSaplingOptions(&xml);

    if (!mAdultSpeciesGrid.isValid() && mSaplingSeedWeight < 1.0 && mModel && mModel->heightGrid() && mModel->speciesSet()) {
        // set up potential seed sources (i.e. adult trees) to steer placement of saplings closer to pot. seed sources
        mAdultSpeciesGrid.setup(mModel->heightGrid()->metricRect(),
                                mModel->heightGrid()->cellsize(),
                                mModel->speciesSet()->count());
        for (const ResourceUnit *ru : mModel->ruList()) {
            for (const Tree &t : ru->constTrees()) {
                if (t.species() && t.age() > t.species()->maturityAge())
                    mAdultSpeciesGrid.mark(t.positionIndex() / cPxPerHeight, t.species()->index());
            }
        }
    }

    // Validate columns early before parallel execution
    if (init_file.rowCount() > 0)
        validateSaplingInitColumns(init_file);

    // Group rows by stand_id in deterministic sorted order (handles non-contiguous rows too).
    QMap<int, QVector<int>> rowsByStand;
    for (int i = 0; i < init_file.rowCount(); ++i) {
        int row_stand = init_file.value(i, istandid).toInt();
        if (row_stand >= 0)
            rowsByStand[row_stand].push_back(i);
    }
    if (rowsByStand.isEmpty())
        return;

    QElapsedTimer timer;
    timer.start();

    const uint32_t masterSeed = static_cast<uint32_t>(RandomGenerator::randInt());
    QVector<SaplingStandJob> jobs(rowsByStand.size());
    QVector<SaplingStandJob*> jobPtrs(rowsByStand.size());
    int idx = 0;
    for (auto it = rowsByStand.constBegin(); it != rowsByStand.constEnd(); ++it, ++idx) {
        jobs[idx].standId = it.key();
        jobs[idx].init = &init_file;
        jobs[idx].rows = it.value();
        jobs[idx].seed = StandInitMath::mixStandSeed(masterSeed, it.key());
        jobPtrs[idx] = &jobs[idx];
    }

    auto worker = [this](SaplingStandJob *job) {
        try {
            computeStandSaplings(*job);
        } catch (const IException &e) {
            mModel->threadExec().throwError(e.message());
        }
    };

    const_cast<ThreadRunner&>(mModel->threadExec()).clearErrors();
    mModel->threadExec().run(worker, jobPtrs, false);
    const_cast<ThreadRunner&>(mModel->threadExec()).checkErrors();

    // GrassCover uses global RandomCustomPDF / irandom(), so apply it serially after parallel sapling init.
    const int igrass = init_file.columnIndex("grass_cover");
    if (igrass > -1 && mModel->grassCover() && mModel->grassCover()->enabled()) {
        for (const SaplingStandJob &job : std::as_const(jobs)) {
            if (!sg->isValid(job.standId) || job.rows.isEmpty())
                continue;
            int grass_cover_value = init_file.value(job.rows.first(), igrass).toInt();
            if (grass_cover_value < 0 || grass_cover_value > 100)
                throw IException(QString("The grass cover percentage (column 'grass_cover') for stand '%1' is '%2', which is invalid (expected: 0-100)")
                                     .arg(job.standId)
                                     .arg(grass_cover_value));
            QList<int> indices = sg->gridIndices(job.standId);
            QVector<float*> lif_ptrs;
            lif_ptrs.reserve(indices.size() * cPxPerHeight * cPxPerHeight);
            for (int gridIdx : std::as_const(indices)) {
                QPoint offset = sg->grid().indexOf(gridIdx) * cPxPerHeight;
                for (int y = 0; y < cPxPerHeight; ++y)
                    for (int x = 0; x < cPxPerHeight; ++x)
                        lif_ptrs.push_back(mModel->grid()->ptr(offset.x() + x, offset.y() + y));
            }
            mModel->grassCover()->setInitialValues(lif_ptrs, grass_cover_value);
        }
    }

    int totalCohorts = 0;
    double totalTargets = 0.0;
    for (const SaplingStandJob &j : std::as_const(jobs)) {
        totalCohorts += j.cohortsAdded;
        totalTargets += j.totalTarget;
    }
    qInfo().noquote() << QString("Sapling initialization: %1 stands, %2 cohorts created (target %3) in %4 ms.")
                             .arg(jobs.size())
                             .arg(totalCohorts)
                             .arg(qRound(totalTargets))
                             .arg(timer.elapsed());
}

void StandLoader::processDeadTreeFile(const XmlHelper &xml)
{
    QString filename = xml.value("deadTreeFile", "");
    if (filename.isEmpty())
        return;

    if (!mModel || !mModel->settings().carbonCycleEnabled)
        throw IException("DeadTree-Init: 'model.initialization.deadTreeFile' requires the carbon/soil cycle to be enabled (model.settings.soil.carbonCycleEnabled).");

    const MapGrid *sg = mCurrentMap ? mCurrentMap : mModel->standGrid();
    if (!sg || !sg->isValid())
        throw IException("DeadTree-Init: 'model.initialization.deadTreeFile' requires an enabled and valid stand grid (model.world.standGrid).");

    filename = GlobalSettings::instance()->path(filename, "init");
    if (!QFile::exists(filename))
        throw IException(QString("load-deadtree-ini-file: file '%1' does not exist.").arg(filename));

    CSVFile init_file(filename);
    const int total = loadDeadTrees(init_file, filename);
    qInfo().noquote() << QString("Dead tree initialization: %1 individual dead trees loaded from '%2'.")
                             .arg(total)
                             .arg(filename);
}

int StandLoader::loadDeadTrees(const CSVFile &init, const QString &fileName)
{
    if (!mModel || !mModel->settings().carbonCycleEnabled)
        throw IException("DeadTree-Init: carbon/soil cycle must be enabled before loading dead trees.");

    const MapGrid *sg = mCurrentMap ? mCurrentMap : mModel->standGrid();
    if (!sg || !sg->isValid())
        throw IException("DeadTree-Init: a valid stand grid (model.world.standGrid) is required.");

    const int istandid = init.columnIndex("stand_id");
    const int ispecies = init.columnIndex("species");
    const int icount = init.columnIndex("count");
    const int idbh_from = init.columnIndex("dbh_from");
    const int idbh_to = init.columnIndex("dbh_to");
    const int ihd = init.columnIndex("hd");
    const int idecay = init.columnIndex("decay_class");
    const int istanding = init.columnIndex("standing");
    if (istandid < 0 || ispecies < 0 || icount < 0 || idbh_from < 0 || idbh_to < 0 ||
        ihd < 0 || idecay < 0 || istanding < 0) {
        throw IException(QString("DeadTree-Init: file '%1' is missing required columns "
                                 "(expected: stand_id, species, count, dbh_from, dbh_to, hd, decay_class, standing).")
                             .arg(fileName));
    }

    if (init.rowCount() == 0)
        return 0;

    struct DeadTreeInitRow {
        const Species *species = nullptr;
        double count = 0.;
        double dbhFrom = 0.;
        double dbhTo = 0.;
        double hd = 0.;
        int decayClass = 1;
        bool standing = true;
    };

    const SpeciesSet *speciesSet = mModel->speciesSet();
    const double minSingleDbh = Snag::singleTreeThreshold();
    const double *decayThresholds = Snag::decayClassThresholds();

    QMap<int, QVector<DeadTreeInitRow>> rowsByStand;
    for (int r = 0; r < init.rowCount(); ++r) {
        bool ok = false;
        const int standId = init.value(r, istandid).toInt(&ok);
        if (!ok) {
            throw IException(QString("DeadTree-Init: invalid stand_id '%1' in '%2' row %3.")
                                 .arg(init.value(r, istandid).toString(), fileName).arg(r + 1));
        }

        const QString spName = init.value(r, ispecies).toString().trimmed();
        const Species *sp = speciesSet ? speciesSet->species(spName) : nullptr;
        if (!sp) {
            throw IException(QString("DeadTree-Init: unknown species '%1' in '%2' row %3.")
                                 .arg(spName, fileName).arg(r + 1));
        }

        const double count = init.value(r, icount).toDouble(&ok);
        if (!ok || count < 0.) {
            throw IException(QString("DeadTree-Init: invalid count '%1' in '%2' row %3.")
                                 .arg(init.value(r, icount).toString(), fileName).arg(r + 1));
        }

        bool ok2 = false;
        const double dbhFrom = init.value(r, idbh_from).toDouble(&ok);
        const double dbhTo = init.value(r, idbh_to).toDouble(&ok2);
        if (!ok || dbhFrom <= 0. || !ok2 || dbhTo < dbhFrom) {
            throw IException(QString("DeadTree-Init: invalid DBH range [%1, %2] in '%3' row %4.")
                                 .arg(init.value(r, idbh_from).toString(),
                                      init.value(r, idbh_to).toString(),
                                      fileName).arg(r + 1));
        }
        if (dbhFrom < minSingleDbh) {
            throw IException(QString("DeadTree-Init: dbh_from (%1 cm) is below model.settings.soil.swdDBHSingle (%2 cm) in '%3' row %4.")
                                 .arg(dbhFrom).arg(minSingleDbh).arg(fileName).arg(r + 1));
        }

        const double hd = init.value(r, ihd).toDouble(&ok);
        if (!ok || hd <= 0.) {
            throw IException(QString("DeadTree-Init: invalid hd ratio '%1' in '%2' row %3.")
                                 .arg(init.value(r, ihd).toString(), fileName).arg(r + 1));
        }

        const int decayClass = init.value(r, idecay).toInt(&ok);
        if (!ok || decayClass < 1 || decayClass > 5) {
            throw IException(QString("DeadTree-Init: invalid decay_class '%1' (expected 1..5) in '%2' row %3.")
                                 .arg(init.value(r, idecay).toString(), fileName).arg(r + 1));
        }

        const QString standStr = init.value(r, istanding).toString().trimmed().toLower();
        bool standing = true;
        if (standStr == QLatin1String("1") || standStr == QLatin1String("true") ||
            standStr == QLatin1String("yes") || standStr == QLatin1String("s")) {
            standing = true;
        } else if (standStr == QLatin1String("0") || standStr == QLatin1String("false") ||
                   standStr == QLatin1String("no") || standStr == QLatin1String("d")) {
            standing = false;
        } else {
            throw IException(QString("DeadTree-Init: invalid 'standing' value '%1' in '%2' row %3 (expected 1/0, true/false, yes/no, or S/D).")
                                 .arg(init.value(r, istanding).toString(), fileName).arg(r + 1));
        }

        if (standId >= 0) {
            DeadTreeInitRow rowItem;
            rowItem.species = sp;
            rowItem.count = count;
            rowItem.dbhFrom = dbhFrom;
            rowItem.dbhTo = dbhTo;
            rowItem.hd = hd;
            rowItem.decayClass = decayClass;
            rowItem.standing = standing;
            rowsByStand[standId].push_back(rowItem);
        }
    }

    if (rowsByStand.isEmpty())
        return 0;

    struct ValidDeadTreePixel {
        QPoint lifCorner;
        ResourceUnit *ru;
    };

    int totalCreated = 0;
    QSet<ResourceUnit*> touchedRUs;
    QHash<ResourceUnit*, CNPool> initDownedByRu;

    for (auto it = rowsByStand.constBegin(); it != rowsByStand.constEnd(); ++it) {
        const int standId = it.key();
        if (!sg->isValid(standId))
            continue;
        const QList<int> indices = sg->gridIndices(standId);
        if (indices.isEmpty())
            continue;

        QVector<ValidDeadTreePixel> validPixels;
        validPixels.reserve(indices.size());
        for (int gridIdx : indices) {
            const QPoint p10 = sg->grid().indexOf(gridIdx);
            if (!mModel->heightGrid()->constValueAtIndex(p10).isValid())
                continue;
            ResourceUnit *ru = mModel->ru(sg->grid().cellCenterPoint(p10));
            if (!ru || ru->id() == -1 || !ru->snag())
                continue;
            validPixels.push_back({p10 * cPxPerHeight, ru});
        }
        if (validPixels.isEmpty())
            continue;

        const double area_ha = static_cast<double>(validPixels.size()) * cHeightPixelArea / cRUArea;

        for (const DeadTreeInitRow &rowItem : it.value()) {
            const int n = static_cast<int>(std::floor(rowItem.count * area_ha + 0.5));
            if (n <= 0)
                continue;

            double remLow = 0.0;
            double remHigh = 1.0;
            switch (rowItem.decayClass) {
            case 1: remLow = decayThresholds[3]; remHigh = 1.0; break;
            case 2: remLow = decayThresholds[2]; remHigh = decayThresholds[3]; break;
            case 3: remLow = decayThresholds[1]; remHigh = decayThresholds[2]; break;
            case 4: remLow = decayThresholds[0]; remHigh = decayThresholds[1]; break;
            case 5:
                remLow = (decayThresholds[0] > 0.055) ? 0.055 : 0.5 * decayThresholds[0];
                remHigh = decayThresholds[0];
                break;
            default: break;
            }
            const double epsFloor = remLow + 1e-6 * (remHigh - remLow);

            for (int i = 0; i < n; ++i) {
                const double dbh = nrandom(rowItem.dbhFrom, rowItem.dbhTo);
                const double height = dbh / 100.0 * rowItem.hd;
                const double remaining = (remHigh > remLow) ? nrandom(epsFloor, remHigh) : remHigh;

                int yrsStanding = 0;
                int yrsDowned = 0;
                if (rowItem.standing) {
                    const double k = rowItem.species->snagKsw();
                    yrsStanding = (k > 0. && remaining < 1.0) ? std::max(0, qRound(-std::log(remaining) / k)) : 0;
                } else {
                    const double k = rowItem.species->snagKyr();
                    yrsDowned = std::max(1, (k > 0. && remaining < 1.0) ? qRound(-std::log(remaining) / k) : 1);
                }

                const ValidDeadTreePixel &px = validPixels[irandom(0, validPixels.size())];
                const int subPx = irandom(0, cPxPerHeight * cPxPerHeight);
                const QPoint lifPos = px.lifCorner + QPoint(subPx / cPxPerHeight, subPx % cPxPerHeight);
                const QPointF coord = mModel->grid()->cellCenterPoint(lifPos);

                DeadTree dt = DeadTree::createInitialized(rowItem.species, coord.x(), coord.y(),
                                                          dbh, height, remaining,
                                                          rowItem.standing, yrsStanding, yrsDowned);
                px.ru->snag()->deadTrees().push_back(dt);
                touchedRUs.insert(px.ru);
                ++totalCreated;

                if (!rowItem.standing) {
                    // Option L1: add downed stem C and N directly to Soil::mYR before Year 0 outputs
                    const CNPair downedCN(dt.biomass() * biomassCFraction,
                                          dt.initialBiomass() * biomassCFraction / rowItem.species->cnWood());
                    initDownedByRu[px.ru].add(downedCN, rowItem.species->snagKyr());
                }
            }
        }
    }

    for (auto it = initDownedByRu.constBegin(); it != initDownedByRu.constEnd(); ++it) {
        if (it.key()->soil() && it.value().C > 0.)
            it.key()->soil()->addInitialRefractory(it.value(), it.value().C);
    }
    for (ResourceUnit *ru : std::as_const(touchedRUs))
        ru->snag()->updateTotals();

    return totalCreated;
}

void StandLoader::evaluateDebugTrees()
{
    // evaluate debugging
    QString dbg_str = GlobalSettings::instance()->settings().paramValueString("debug_tree");
    int counter=0;
    if (!dbg_str.isEmpty()) {
        if (dbg_str == "debugstamp") {
            qDebug() << "debug_tree = debugstamp: try touching all trees...";
            // try to force an error if a stamp is invalid
            AllTreeIterator at(GlobalSettings::instance()->model());
            double total_offset=0.;
            while (Tree *t=at.next()) {
                total_offset += t->stamp()->offset();
                if (!GlobalSettings::instance()->model()->grid()->isIndexValid(t->positionIndex()))
                    qDebug() << "evaluateDebugTrees: debugstamp: invalid position found!";
            }
            qDebug() << "debug_tree = debugstamp: try touching all trees finished..." << total_offset;
            return;
        }
        TreeWrapper tw;
        Expression dexp(dbg_str, &tw); // load expression dbg_str and enable external model variables
        AllTreeIterator at(GlobalSettings::instance()->model());
        double result;
        while (Tree *t = at.next()) {
            tw.setTree(t);
            result = dexp.execute();
            if (result) {
                t->enableDebugging();
                counter++;
            }
        }
        qDebug() << "evaluateDebugTrees: enabled debugging for" << counter << "trees.";
    }
}

/// load a single init file. Calls loadPicusFile() or loadiLandFile()
/// @param fileName file to load
/// @param type init mode. allowed: "picus"/"single" or "iland"/"distribution"
int StandLoader::loadInitFile(const QString &fileName, const QString &type, int stand_id, ResourceUnit *ru)
{
    QString pathFileName = GlobalSettings::instance()->path(fileName, "init");
    if (!QFile::exists(pathFileName))
        throw IException(QString("StandLoader::loadInitFile: File '%1' does not exist!").arg(pathFileName));

    if (type=="picus" || type=="single")
        return loadPicusFile(pathFileName, ru, stand_id);
    if (type=="iland" || type=="distribution")
        return loadiLandFile(pathFileName, ru, stand_id);

    throw IException(QString("StandLoader::loadInitFile: unknown initalization.type: '%1'").arg(type));
}

int StandLoader::loadPicusFile(const QString &fileName, ResourceUnit *ru, int stand_id)
{
    QStringList content = Helper::loadTextFileLines(fileName);
    if (content.isEmpty()) {
        qDebug() << "file not found: " + fileName;
        return 0;
    }
    return loadSingleTreeList(content, ru, stand_id, fileName);
}

/** load a list of trees (given by content) to a resource unit. Param fileName is just for error reporting.
  returns the number of loaded trees.
  */
int StandLoader::loadSingleTreeList(QStringList content, ResourceUnit *ru_offset, int stand_id, const QString &fileName)
{
    QPointF offset;
    if (ru_offset && stand_id<=0) {
        offset = ru_offset->boundingBox().topLeft();
    }

    ResourceUnit *ru;

    SpeciesSet *speciesSet = GlobalSettings::instance()->model()->speciesSet();
    const Grid<ResourceUnit*> &rugrid = GlobalSettings::instance()->model()->RUgrid();

    int lineno=0;
    for (const auto &line : content) {
        if (line.contains("<trees>")) {
            content.removeAt(lineno);
            size_t l = content.indexOf("</trees>");
            if (l>0)
                content.removeAt(l);
            break;
        }
        if (lineno++ > 100)
            break;
    }

    CSVFile infile;
    infile.loadFromStringList(content);

    int iID = infile.columnIndex("id");
    int iX = infile.columnIndex("x");
    int iY = infile.columnIndex("y");
    int iBhd = infile.columnIndex("bhdfrom");
    if (iBhd<0)
        iBhd = infile.columnIndex("dbh");
    double height_conversion = 100.;
    int iHeight =infile.columnIndex("treeheight");
    if (iHeight<0) {
        iHeight = infile.columnIndex("height");
        height_conversion = 1.; // in meter
    }
    int iSpecies = infile.columnIndex("species");
    int iAge = infile.columnIndex("age");
    if (iX==-1 || iY==-1 || iBhd==-1 || iSpecies==-1 || iHeight==-1)
        throw IException(QString("Initfile %1 is not valid!\nRequired columns are: x,y, bhdfrom or dbh, species, treeheight or height.").arg(fileName));

    double dbh;
    bool ok;
    int cnt=0;
    QString speciesid;
    for (int i=0;i<infile.rowCount();i++) {
        dbh = infile.value(i, iBhd).toDouble();

        QPointF f;
        f.setX( infile.value(i, iX).toDouble() );
        f.setY( infile.value(i, iY).toDouble() );
        f += offset; // if the input is relative to a given resource unit

        // position valid?
        if (!rugrid.coordValid(f))
            continue;

        if (!mModel->heightGrid()->valueAt(f).isValid())
            continue;

        // get resource unit
        ru = rugrid.constValueAt(f);
        if (!ru)
            continue;

        Tree &tree = ru->newTree();
        tree.setPosition(f);
        if (iID>=0)
            tree.setId(infile.value(i, iID).toInt());

        tree.setDbh(dbh);
        tree.setHeight(infile.value(i,iHeight).toDouble()/height_conversion); // convert from Picus-cm to m if necessary

        speciesid = infile.value(i,iSpecies).toString();
        int picusid = speciesid.toInt(&ok);
        if (ok) {
            int idx = picusSpeciesIds.indexOf(picusid);
            if (idx==-1)
                throw IException(QString("Loading init-file: invalid Picus-species-id. Species: %1").arg(picusid));
            speciesid = iLandSpeciesIds[idx];
        }
        Species *s = speciesSet->species(speciesid);
        if (!ru || !s)
            throw IException(QString("Loading init-file: either resource unit or species invalid. Species: %1").arg(speciesid));
        tree.setSpecies(s);

        ok = true;
        if (iAge>=0)
           tree.setAge(infile.value(i, iAge).toInt(&ok), tree.height()); // this is a *real* age
        if (iAge<0 || !ok || tree.age()==0)
           tree.setAge(0, tree.height()); // no real tree age available

        tree.setRU(ru);
        tree.setup();
        if (mAdultSpeciesGrid.isValid())
            mAdultSpeciesGrid.mark(tree.positionIndex() / cPxPerHeight, s->index());
        cnt++;
    }
    return cnt;
}

/** initialize trees on a resource unit based on dbh distributions.
  use a fairly clever algorithm to determine tree positions.
  see https://iland-model.org/initialize+trees
  @param content tree init file (including headers) in a string
  @param ru resource unit
  @param fileName source file name (for error reporting)
  @return number of trees added
  */
int StandLoader::loadDistributionList(const QStringList &content, ResourceUnit *ru, int stand_id, const QString &fileName)
{
    int total_count = parseInitFile(content, fileName, ru);
    if (total_count==0)
        return 0;

    // setup the random distribution
    QString density_func = GlobalSettings::instance()->settings().value("model.initialization.randomFunction", "1-x^2");
    if (logLevelInfo()) qDebug() << "density function:" << density_func;
    if (!mRandom || (mRandom->densityFunction()!= density_func)) {
        delete mRandom;
        mRandom=new RandomCustomPDF(density_func);
        if (logLevelInfo()) qDebug() << "new probabilty density function:" << density_func;
    }
    prepareLegacyPdfCdf();

    if (stand_id>0) {
        // execute stand based initialization
        executeiLandInitStand(stand_id);
    } else {
        // execute the initialization based on single resource units (in this case we care for the ru parameter)
        ResourceUnit *ru_load = ru ? ru : GlobalSettings::instance()->model()->ru();
        executeiLandInit(ru_load);
        ru_load->cleanTreeList();
    }
    return total_count;
}

int StandLoader::parseInitFile(const QStringList &content, const QString &fileName, ResourceUnit* ru)
{
    if (!ru)
        ru = mModel->ru();
    Q_ASSERT(ru!=nullptr);
    SpeciesSet *speciesSet = ru->speciesSet(); // of default RU
    Q_ASSERT(speciesSet!=nullptr);

    CSVFile infile;
    infile.loadFromStringList(content);

    int icount = infile.columnIndex("count");
    int ispecies = infile.columnIndex("species");
    int idbh_from = infile.columnIndex("dbh_from");
    int idbh_to = infile.columnIndex("dbh_to");
    int ihd = infile.columnIndex("hd");
    int iage = infile.columnIndex("age");
    int idensity = infile.columnIndex("density");
    if (icount<0 || ispecies<0 || idbh_from<0 || idbh_to<0 || ihd<0 || iage<0)
        throw IException(QString("load-ini-file: file '%1' containts not all required fields (count, species, dbh_from, dbh_to, hd, age).").arg(fileName));

    int istandid = infile.columnIndex("stand_id");
    mInitItems.clear();
    mStandInitItems.clear();

    InitFileItem item;
    bool ok;
    int total_count = 0;
    for (int row=0;row<infile.rowCount();row++) {
        item.count = infile.value(row, icount).toDouble();
        total_count += item.count;
        item.dbh_from = infile.value(row, idbh_from).toDouble();
        item.dbh_to = infile.value(row, idbh_to).toDouble();
        item.hd = infile.value(row, ihd).toDouble();
        if (item.hd==0. || item.dbh_from / 100. * item.hd < cSapHeight)
            qInfo() << QString("load init file: file '%1' tries to init trees below minimum height. hd=%2, dbh=%3.").arg(fileName).arg(item.hd).arg(item.dbh_from) ;
        ok = true;
        if (iage>=0)
            item.age = infile.value(row, iage).toInt(&ok);
        if (iage<0 || !ok)
            item.age = 0;

        item.species = speciesSet->species(infile.value(row, ispecies).toString());
        if (idensity>=0)
            item.density = infile.value(row, idensity).toDouble();
        else
            item.density = 0.;
        if (item.density<-1)
            throw IException(QString("load-ini-file: invalid value for density. Allowed range is -1..1: '%1' in file '%2', line %3.")
                             .arg(item.density)
                             .arg(fileName)
                             .arg(row));
        if (!item.species) {
            throw IException(QString("load-ini-file: unknown speices '%1' in file '%2', line %3.")
                             .arg(infile.value(row, ispecies).toString())
                             .arg(fileName)
                             .arg(row));
        }
        if (istandid>=0) {
            int standid = infile.value(row,istandid).toInt();
            mStandInitItems[standid].push_back(item);
        } else {
            mInitItems.push_back(item);
        }
    }
    return total_count;
}

int StandLoader::loadiLandFile(const QString &fileName, ResourceUnit *ru, int stand_id)
{
    if (!QFile::exists(fileName))
        throw IException(QString("load-ini-file: file '%1' does not exist.").arg(fileName));
    QStringList content = Helper::loadTextFileLines(fileName);
    return loadDistributionList(content, ru, stand_id, fileName);
}

void StandLoader::executeiLandInit(ResourceUnit *ru)
{
    QPointF offset = ru->boundingBox().topLeft();
    QPoint offsetIdx = GlobalSettings::instance()->model()->grid()->indexAt(offset);

    QMultiMap<int, int> tree_map;

    QVector<QPair<int, double> > tcount; // counts
    for (int i=0;i<100;i++)
        tcount.push_back(QPair<int,double>(i,0.));

    int key;
    double rand_val, rand_fraction;
    int total_count = 0;
    for (const InitFileItem &item : std::as_const(mInitItems)) {
        rand_fraction = fabs(double(item.density));
        for (int i=0;i<item.count;i++) {
            int tree_idx = ru->newTreeIndex();
            Tree &tree = ru->trees()[tree_idx];
            tree.setDbh(nrandom(item.dbh_from, item.dbh_to));
            tree.setHeight(tree.dbh()/100. * item.hd);
            tree.setSpecies(item.species);
            if (item.age<=0)
                tree.setAge(0,tree.height());
            else
                tree.setAge(item.age, tree.height());
            tree.setRU(ru);
            tree.setup();
            total_count++;

            rand_val = mRandom->get();
            if (item.density<0)
                rand_val = 1. - rand_val;
            rand_val = rand_val * rand_fraction + drandom()*(1.-rand_fraction);

            key = limit(int(100*rand_val), 0, 99);
            tree_map.insert(tcount[key].first, tree_idx);
            tcount[key].second+=tree.basalArea();
            if ( (total_count < 20 && i%2==0)
                || (total_count<100 && i%10==0 )
                || (i%30==0) ) {
                std::sort(tcount.begin(), tcount.end(), sortPairLessThan);
            }
        }
        std::sort(tcount.begin(), tcount.end(), sortPairLessThan);
    }

    unsigned int bits;
    int index, pos;
    int c;
    QList<int> trees;
    QPoint tree_pos;

    for (int i=0;i<100;i++) {
        trees = tree_map.values(i);
        c = trees.count();
        QPointF pixel_center = ru->boundingBox().topLeft() + QPointF((i/10)*10. + 5., (i%10)*10. + 5.);
        if (!mModel->heightGrid()->valueAt(pixel_center).isValid()) {
            for (int tree_idx : std::as_const(trees)) {
                ru->trees()[tree_idx].die();
            }
            continue;
        }

        bits = 0;
        index = -1;
        double r;
        for (int tree_idx : std::as_const(trees)) {
            if (c>18) {
                index = (index + 1)%25;
            } else {
                int stop=1000;
                index = 0;
                do {
                    r = drandom();
                    index = limit(int(25 *  r*r), 0, 24);
                } while (isBitSet(bits, index)==true && stop--);
                if (!stop)
                    qDebug() << "executeiLandInit: found no free bit.";
                setBit(bits, index, true);
            }
            pos = ru->index()%2?evenlist[index]:unevenlist[index];
            tree_pos = offsetIdx
                       + QPoint(5*(i/10), 5*(i%10))
                       + QPoint(pos/5, pos%5);
            ru->trees()[tree_idx].setPosition(tree_pos);
            if (mAdultSpeciesGrid.isValid())
                mAdultSpeciesGrid.mark(tree_pos / cPxPerHeight, ru->trees()[tree_idx].species()->index());
        }
    }
}

void StandLoader::computeStandTreesWeighted(StandTreeJob &job) const
{
    const MapGrid *grid = mCurrentMap ? mCurrentMap : mModel->standGrid();
    if (!grid)
        return;

    QList<int> indices = grid->gridIndices(job.standId);
    if (indices.isEmpty()) {
        qDebug() << "stand" << job.standId << "not in project area. No init performed.";
        return;
    }

    QVector<QPoint> pixelOffsets;
    QVector<ResourceUnit*> pixelRUs;
    std::vector<float> pixelHMax;
    pixelOffsets.reserve(indices.size());
    pixelRUs.reserve(indices.size());
    pixelHMax.reserve(static_cast<size_t>(indices.size()));

    for (int i : std::as_const(indices)) {
        QPoint px = grid->grid().indexOf(i);
        ResourceUnit *ru = mModel->ru(grid->grid().cellCenterPoint(px));
        if (ru) {
            pixelOffsets.push_back(px);
            pixelRUs.push_back(ru);
            pixelHMax.push_back(mInitHeightGrid ? mInitHeightGrid->valueAtIndex(px) : -1.f);
        } else {
            qDebug() << "Init: no valid resource unit at" << grid->grid().cellCenterPoint(px) << "for stand" << job.standId;
        }
    }
    if (pixelOffsets.isEmpty()) {
        qDebug() << "Init: skipping stand" << job.standId << ", no valid pixels.";
        return;
    }

    const int M = pixelOffsets.size();
    const double areaFactor = grid->area(job.standId) / cRUArea;
    std::mt19937 rng(job.seed);

    job.stats.areaHa = areaFactor;
    job.stats.pixels = M;
    double sumRsH = 0.0;
    int nRsH = 0;
    double maxRsH = 0.0;
    for (int j = 0; j < M; ++j) {
        if (pixelHMax[static_cast<size_t>(j)] >= 0.f) {
            double h = static_cast<double>(pixelHMax[static_cast<size_t>(j)]);
            sumRsH += h;
            maxRsH = std::max(maxRsH, h);
            ++nRsH;
        }
    }
    job.stats.nRsHMax = nRsH;
    job.stats.meanRsHMax = (nRsH > 0) ? (sumRsH / nRsH) : 0.0;
    job.stats.maxRsHMax = maxRsH;

    // Pre-generate all trees in this stand with actual sampled heights and
    // Reineke loads (fraction of space taken up by the tree on a pixel)
    QVector<PreGenTree> trees;
    QVector<int> standSpeciesIndices;
    QHash<int, int> globalToLocalSp;
    std::vector<float> heights;
    double totalLoad = 0.0;

    job.itemStats.resize(job.items->size());
    for (int itemIdx = 0; itemIdx < job.items->size(); ++itemIdx) {
        const InitFileItem &item = (*job.items)[itemIdx];
        if (item.species)
            job.itemStats[itemIdx].speciesId = item.species->id();
        int count = static_cast<int>(item.count * areaFactor + 0.5);
        if (count <= 0)
            continue;
        const int spIdx = item.species->index();
        int localSp = globalToLocalSp.value(spIdx, -1);
        if (localSp < 0) {
            localSp = standSpeciesIndices.size();
            globalToLocalSp.insert(spIdx, localSp);
            standSpeciesIndices.push_back(spIdx);
        }
        const double rReineke = StandInitMath::adultReinekeR(item.species->lightResponseClass());
        const double itemDensity = std::clamp(item.density, -1.0, 1.0);

        trees.reserve(trees.size() + count);
        heights.reserve(heights.size() + static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            double dbh = item.dbh_from + sampleUniform01(rng) * (item.dbh_to - item.dbh_from);
            double h = dbh / 100.0 * item.hd;
            double load = StandInitMath::reinekeLoad(dbh, rReineke);
            PreGenTree t;
            t.species = item.species;
            t.itemIdx = itemIdx;
            t.localSpIdx = localSp;
            t.dbh = static_cast<float>(dbh);
            t.height = static_cast<float>(h);
            t.age = item.age;
            t.density = itemDensity;
            t.reinekeLoad = load;
            trees.push_back(t);
            heights.push_back(t.height);
            totalLoad += load;
        }
    }

    if (trees.isEmpty())
        return;

    job.standTopHeight = static_cast<float>(StandInitMath::standTopHeight(std::move(heights), areaFactor));
    const double meanLoad = totalLoad / static_cast<double>(M);
    const double lMax = (mStockingCap > 0.0) ? std::max(mStockingCap, 1.1 * meanLoad) : 0.0;
    job.stats.meanLoad = meanLoad;
    job.stats.stockingCap = lMax;
    const bool collectDebug = logLevelDebug();

    std::vector<float> standRawScores;
    if (mInitSpeciesGrid) {
        mInitSpeciesGrid->computeStandScores(pixelOffsets, standSpeciesIndices, mNormalizeOrphanClasses, standRawScores);
    }

    // Group trees into ~10% relative height bins, processed tallest-first.
    std::map<int, QVector<int>, std::greater<int>> heightBins;
    for (int i = 0; i < trees.size(); ++i) {
        int bin = static_cast<int>(std::floor(10.0 * std::log(std::max(1.0f, trees[i].height))));
        heightBins[bin].push_back(i);
    }

    std::vector<double> pixelLoad(static_cast<size_t>(M), 0.0);
    QVector<QVector<int>> treesOnPixel(M);

    // **************************************************
    // Find the best 10m pixel for each tree of the stand
    // **************************************************
    for (auto binIt = heightBins.begin(); binIt != heightBins.end(); ++binIt) {
        QVector<int> &binTrees = binIt->second;
        if (binTrees.isEmpty())
            continue;

        double hSum = 0.0;
        for (int ti : binTrees)
            hSum += static_cast<double>(trees[ti].height);
        // bin (mean) tree height
        const double hBin = hSum / static_cast<double>(binTrees.size());

        std::shuffle(binTrees.begin(), binTrees.end(), rng);

        // Identify distinct (species, density) groups in this bin.
        QVector<BinGroupKey> groups;
        QVector<int> treeGroup(binTrees.size());
        for (int idx = 0; idx < binTrees.size(); ++idx) {
            const PreGenTree &t = trees[binTrees[idx]];
            BinGroupKey key{t.localSpIdx, t.density};
            int g = groups.indexOf(key);
            if (g < 0) {
                g = groups.size();
                groups.push_back(key);
            }
            treeGroup[idx] = g;
        }

        std::vector<double> wHBin(static_cast<size_t>(M), 1.0);
        std::vector<uint8_t> fbBin(static_cast<size_t>(M), 0);
        if (mInitHeightGrid) {
            for (int j = 0; j < M; ++j) {
                bool fb = false;
                // (1) height score
                // response for height of current bin relative RS height (if available)
                wHBin[static_cast<size_t>(j)] = StandInitMath::heightFitWeight(
                    hBin, pixelHMax[static_cast<size_t>(j)], mHeightGridResponse.get(), fb);
                // remember if a fallback was triggered in heightFitWeight
                fbBin[static_cast<size_t>(j)] = fb ? 1 : 0;
            }
        }

        const int G = groups.size();
        std::vector<std::vector<double>> wRS(static_cast<size_t>(G), std::vector<double>(static_cast<size_t>(M), 1.0));
        std::vector<std::vector<double>> wSpBin(static_cast<size_t>(G), std::vector<double>(static_cast<size_t>(M), 1.0));
        QVector<SumTree> sumTrees(G);

        // Part 1: preprocess weights
        for (int g = 0; g < G; ++g) {
            const BinGroupKey &gk = groups[g];
            const size_t spOffset = static_cast<size_t>(gk.localSpIdx * M);
            sumTrees[g].resize(M);

            // calculate static weights (species affinity x height fit) for
            // all pixels for the current height bin and species
            for (int j = 0; j < M; ++j) {
                const double wH = wHBin[static_cast<size_t>(j)];

                double relH = 1.0;
                if (mInitHeightGrid && pixelHMax[static_cast<size_t>(j)] > 0.f)
                    relH = hBin / static_cast<double>(pixelHMax[static_cast<size_t>(j)]);
                else if (job.standTopHeight > 0.f)
                    relH = hBin / static_cast<double>(job.standTopHeight);

                // (2) species score
                // based on (static) affinity table, and canopy position
                // (high species weight only where the satellite can see it well, not in lower crown
                double rawSp = mInitSpeciesGrid ? static_cast<double>(standRawScores[spOffset + static_cast<size_t>(j)]) : 1.0;
                double wS = mInitSpeciesGrid
                                ? StandInitMath::canopyAttenuatedSpeciesScore(rawSp, relH, mCanopyWeightResponse.get(), mSpeciesWeight)
                                : 1.0;

                // (3) calculate static weight (height x species)
                double staticW = wH * wS;
                wRS[static_cast<size_t>(g)][static_cast<size_t>(j)] = staticW;
                wSpBin[static_cast<size_t>(g)][static_cast<size_t>(j)] = wS;
                // update sumTree with current stocking load
                sumTrees[g].setLeaf(j, staticW * StandInitMath::stockingWeight(pixelLoad[static_cast<size_t>(j)], gk.density, lMax));
            }
            sumTrees[g].build();

            // If user-supplied species matrix gave zero everywhere for this group, fall back to height + stocking.
            if (sumTrees[g].total() <= 0.0 && mInitSpeciesGrid) {
                for (int j = 0; j < M; ++j) {
                    const double wH = wHBin[static_cast<size_t>(j)];
                    wRS[static_cast<size_t>(g)][static_cast<size_t>(j)] = wH;
                    wSpBin[static_cast<size_t>(g)][static_cast<size_t>(j)] = 1.0;
                    sumTrees[g].setLeaf(j, wH * StandInitMath::stockingWeight(pixelLoad[static_cast<size_t>(j)], gk.density, lMax));
                }
                sumTrees[g].build();
            }
        }

        // Part 2:
        // Loop over all trees of the height bin, and find suitable locations
        for (int pos = 0; pos < binTrees.size(); ++pos) {
            const int ti = binTrees[pos];
            const PreGenTree &t = trees[ti];
            const int g = treeGroup[pos];

            // sample a pixel (based on probs given by height x species x cell stocking)
            int j = (sumTrees[g].total() > 0.0)
                        ? sumTrees[g].sample(sampleUniform01(rng))
                        : std::min(M - 1, static_cast<int>(sampleUniform01(rng) * M));

            // the tree is assigned to the pixel j:
            treesOnPixel[j].push_back(ti);

            // collect stats
            const bool isFb = fbBin[static_cast<size_t>(j)] != 0;
            ++job.stats.trees;
            if (isFb)
                ++job.stats.heightFallbacks;

            double rawSpVal = 1.0;
            bool isCanopyTree = false;
            int matchClass = -1;
            if (mInitSpeciesGrid) {
                double relH = 1.0;
                if (mInitHeightGrid && pixelHMax[static_cast<size_t>(j)] > 0.f)
                    relH = static_cast<double>(t.height) / static_cast<double>(pixelHMax[static_cast<size_t>(j)]);
                else if (job.standTopHeight > 0.f)
                    relH = static_cast<double>(t.height) / static_cast<double>(job.standTopHeight);

                rawSpVal = static_cast<double>(standRawScores[static_cast<size_t>(t.localSpIdx * M + j)]);
                // collect stats for upper-canopy trees
                if (relH >= 0.7) {
                    isCanopyTree = true;
                    ++job.stats.canopyTrees;
                    if (rawSpVal >= 0.9) {
                        matchClass = 0;
                        ++job.stats.exactMatch;
                    } else if (rawSpVal >= 0.2) {
                        matchClass = 1;
                        ++job.stats.similarMatch;
                    } else {
                        matchClass = 2;
                        ++job.stats.mismatch;
                    }
                }
            }

            if (collectDebug) {
                const double wH = wHBin[static_cast<size_t>(j)];
                const double wS = wSpBin[static_cast<size_t>(g)][static_cast<size_t>(j)];
                const double wStock = StandInitMath::stockingWeight(pixelLoad[static_cast<size_t>(j)], t.density, lMax);
                job.stats.sumWH += wH;
                job.stats.sumWS += wS;
                job.stats.sumWStock += wStock;

                ItemInitStats &itStats = job.itemStats[t.itemIdx];
                ++itStats.count;
                itStats.sumTreeH += static_cast<double>(t.height);
                if (pixelHMax[static_cast<size_t>(j)] >= 0.f) {
                    itStats.sumPxHMax += static_cast<double>(pixelHMax[static_cast<size_t>(j)]);
                    ++itStats.nPxHMax;
                }
                itStats.sumWH += wH;
                itStats.sumWS += wS;
                itStats.sumRawSp += rawSpVal;
                itStats.sumWStock += wStock;
                itStats.sumLoad += pixelLoad[static_cast<size_t>(j)];
                if (isFb)
                    ++itStats.heightFallbacks;
                if (isCanopyTree) {
                    ++itStats.canopyTrees;
                    if (matchClass == 0) ++itStats.exactMatch;
                    else if (matchClass == 1) ++itStats.similarMatch;
                    else ++itStats.mismatch;
                }
            }

            // update the space occupied on the selected cell (and update the sumTree)
            pixelLoad[static_cast<size_t>(j)] += t.reinekeLoad;
            const double newLoad = pixelLoad[static_cast<size_t>(j)];
            for (int g2 = 0; g2 < G; ++g2) {
                // new cell weight: static weight (height x species) x stocking weight
                double w = wRS[static_cast<size_t>(g2)][static_cast<size_t>(j)]
                           * StandInitMath::stockingWeight(newLoad, groups[g2].density, lMax);
                sumTrees[g2].update(j, w);
            }
        }
    }

    for (double ld : pixelLoad)
        job.stats.maxLoad = std::max(job.stats.maxLoad, ld);

    // **************************************
    // Finalize tree position by setting
    // locations on 2m LIF grid
    // **************************************
    job.placedTrees.reserve(trees.size());
    for (int j = 0; j < M; ++j) {
        const QVector<int> &pixTrees = treesOnPixel[j];
        const int c = pixTrees.size();
        if (c == 0)
            continue;

        unsigned int rBits = 0;
        int rSeqIdx = -1;
        ResourceUnit *ru = pixelRUs[j];
        const bool evenRu = (ru->index() % 2) != 0;

        for (int ti : pixTrees) {
            const PreGenTree &t = trees[ti];
            // find the tree location by "jittering" the position within
            // an general pattern
            int idx25 = sampleSubPixelIndex(c, rSeqIdx, rBits, rng);
            // every other RU has a slightly different pattern
            int pos25 = evenRu ? evenlist[idx25] : unevenlist[idx25];
            QPoint lifPos = pixelOffsets[j] * cPxPerHeight + QPoint(pos25 / cPxPerHeight, pos25 % cPxPerHeight);

            job.placedTrees.push_back(PlacedTree{ru, t.species, lifPos, t.dbh, t.height, t.age});
        }
    }

    if (logLevelInfo())
        qDebug() << "init for stand" << job.standId << "with area (m2)" << grid->area(job.standId)
                 << "count of 10m pixels:" << indices.count() << "initialized trees:" << job.stats.trees;
}

void StandLoader::computeStandTreesLegacy(StandTreeJob &job) const
{
    const MapGrid *grid = mCurrentMap ? mCurrentMap : mModel->standGrid();
    if (!grid)
        return;

    QList<int> indices = grid->gridIndices(job.standId);
    if (indices.isEmpty()) {
        qDebug() << "stand" << job.standId << "not in project area. No init performed.";
        return;
    }

    QList<SInitPixel> pixel_list;
    pixel_list.reserve(indices.size());
    for (int i : std::as_const(indices)) {
        SInitPixel p;
        p.pixelOffset = grid->grid().indexOf(i);
        p.resource_unit = mModel->ru(grid->grid().cellCenterPoint(p.pixelOffset));
        if (mInitHeightGrid)
            p.h_max = mInitHeightGrid->valueAtIndex(p.pixelOffset);
        if (p.resource_unit)
            pixel_list.append(p);
        else
            qDebug() << "Init: no valid resource unit at" << grid->grid().cellCenterPoint(p.pixelOffset)
                     << "for stand" << job.standId << mModel->ru(grid->grid().cellCenterPoint(p.pixelOffset));
    }
    if (pixel_list.isEmpty()) {
        qDebug() << "Init: skipping stand" << job.standId << ", no valid pixels.";
        return;
    }

    const double area_factor = grid->area(job.standId) / cRUArea;
    std::mt19937 rng(job.seed);

    auto sampleCustomPdf = [this, &rng]() -> double {
        if (mLegacyPdfCdf.size() != 100)
            return sampleUniform01(rng);
        double u = sampleUniform01(rng);
        auto it = std::lower_bound(mLegacyPdfCdf.begin(), mLegacyPdfCdf.end(), u);
        int slot = std::clamp(static_cast<int>(it - mLegacyPdfCdf.begin()), 0, 99);
        return (static_cast<double>(slot) + sampleUniform01(rng)) * 0.01;
    };

    QVector<PreGenTree> generated;
    QVector<QVector<int>> treesOnPixel(pixel_list.size());
    // Store pixelOffset -> index in treesOnPixel because pixel_list gets re-sorted
    QHash<QPoint, int> offsetToIdx;
    offsetToIdx.reserve(pixel_list.size());
    for (int j = 0; j < pixel_list.size(); ++j)
        offsetToIdx.insert(pixel_list[j].pixelOffset, j);

    std::vector<float> heights;
    int total_count = 0;
    Species *last_locked_species = nullptr;

    for (const InitFileItem &item : *job.items) {
        if (item.density > 1.) {
            if (total_count == 0) {
                for (SInitPixel &px : pixel_list)
                    px.basal_area = sampleUniform01(rng);
                std::sort(pixel_list.begin(), pixel_list.end(), sortInitPixelLessThan);
                for (SInitPixel &px : pixel_list)
                    px.basal_area = 0.;
            }
            if (item.species != last_locked_species) {
                last_locked_species = item.species;
                std::sort(pixel_list.begin(), pixel_list.end(), sortInitPixelUnlocked);
            }
        } else {
            std::sort(pixel_list.begin(), pixel_list.end(), sortInitPixelLessThan);
            last_locked_species = nullptr;
        }

        const double rand_fraction = std::fabs(item.density);
        const int count = static_cast<int>(item.count * area_factor + 0.5);
        const double init_max_height = item.dbh_to / 100. * item.hd;
        for (int i = 0; i < count; ++i) {
            int key = 0;
            bool found = false;
            int tries = std::max(1, mHeightGridTries);
            while (!found && tries-- > 0) {
                double rand_val = 0.0;
                if (item.density <= 1.) {
                    rand_val = sampleCustomPdf();
                    if (item.density < 0)
                        rand_val = 1. - rand_val;
                    rand_val = rand_val * rand_fraction + sampleUniform01(rng) * (1. - rand_fraction);
                } else {
                    rand_val = sampleUniform01(rng) * qMin(item.density / 100., 1.);
                }
                key = limit(static_cast<int>(pixel_list.count() * rand_val), 0, pixel_list.count() - 1);
                if (mInitHeightGrid && mHeightGridResponse) {
                    const float hMax = pixel_list[key].h_max;
                    double p_value = 0.0;
                    if (hMax < 0.f)
                        p_value = 1.0; // NoData: unconstrained
                    else if (hMax > 0.f)
                        p_value = mHeightGridResponse->calculate(init_max_height / static_cast<double>(hMax));
                    if (sampleUniform01(rng) < p_value)
                        found = true;
                } else {
                    found = true;
                }
                if (!last_locked_species && pixel_list[key].locked)
                    found = false;
            }
            if (!found && mInitHeightGrid)
                ++job.stats.heightFallbacks;

            double dbh = item.dbh_from + sampleUniform01(rng) * (item.dbh_to - item.dbh_from);
            double h = dbh / 100. * item.hd;
            double ba = (dbh / 200.) * (dbh / 200.) * M_PI;

            PreGenTree t;
            t.species = item.species;
            t.dbh = static_cast<float>(dbh);
            t.height = static_cast<float>(h);
            t.age = item.age;
            int ti = generated.size();
            generated.push_back(t);
            heights.push_back(t.height);

            int origIdx = offsetToIdx.value(pixel_list[key].pixelOffset);
            treesOnPixel[origIdx].push_back(ti);
            pixel_list[key].basal_area += ba;
            if (last_locked_species)
                pixel_list[key].locked = true;
            ++total_count;

            if (last_locked_species == nullptr && ((total_count < 20 && i % 2 == 0)
                                                   || (total_count < 100 && i % 10 == 0)
                                                   || (i % 30 == 0))) {
                std::sort(pixel_list.begin(), pixel_list.end(), sortInitPixelLessThan);
            }
        }
    }

    job.stats.trees = total_count;
    job.standTopHeight = static_cast<float>(StandInitMath::standTopHeight(std::move(heights), area_factor));
    job.placedTrees.reserve(generated.size());

    for (const SInitPixel &p : std::as_const(pixel_list)) {
        const QVector<int> &pixTrees = treesOnPixel[offsetToIdx.value(p.pixelOffset)];
        const int c = pixTrees.count();
        if (c == 0)
            continue;

        unsigned int bits = 0;
        int seqIdx = -1;
        const bool evenRu = (p.resource_unit->index() % 2) != 0;
        for (int ti : pixTrees) {
            const PreGenTree &t = generated[ti];
            int idx25 = sampleSubPixelIndex(c, seqIdx, bits, rng);
            int pos25 = evenRu ? evenlist[idx25] : unevenlist[idx25];
            QPoint lifPos = p.pixelOffset * cPxPerHeight + QPoint(pos25 / cPxPerHeight, pos25 % cPxPerHeight);
            job.placedTrees.push_back(PlacedTree{p.resource_unit, t.species, lifPos, t.dbh, t.height, t.age});
        }
    }

    if (logLevelInfo())
        qDebug() << "init for stand" << job.standId << "with area" << "area (m2)" << grid->area(job.standId)
                 << "count of 10m pixels:" << indices.count() << "initialized trees:" << total_count;
}

void StandLoader::commitPlacedTrees(const QVector<StandTreeJob> &jobs)
{
    // Pre-reserve ResourceUnit tree vectors in deterministic stand order.
    QHash<ResourceUnit*, int> countsPerRu;
    for (const StandTreeJob &job : jobs) {
        for (const PlacedTree &pt : job.placedTrees) {
            countsPerRu[pt.ru] += 1;
        }
    }
    for (auto it = countsPerRu.constBegin(); it != countsPerRu.constEnd(); ++it) {
        it.key()->trees().reserve(it.key()->trees().size() + it.value());
    }

    const bool checkLifGrid = (mModel && mModel->grid());
    for (const StandTreeJob &job : jobs) {
        if (job.standTopHeight > 0.f)
            mStandTopHeights.insert(job.standId, job.standTopHeight);

        for (const PlacedTree &pt : job.placedTrees) {
            Tree &tree = pt.ru->newTree();
            tree.setDbh(pt.dbh);
            tree.setHeight(pt.height);
            tree.setSpecies(pt.species);
            if (pt.age <= 0)
                tree.setAge(0, tree.height());
            else
                tree.setAge(pt.age, tree.height());
            tree.setRU(pt.ru);
            tree.setup();
            tree.setPosition(pt.lifPos);
            if (checkLifGrid && !mModel->grid()->isIndexValid(pt.lifPos))
                qDebug() << "Standloader: invalid position!";

            if (mAdultSpeciesGrid.isValid())
                mAdultSpeciesGrid.mark(pt.lifPos / cPxPerHeight, pt.species->index());
        }
    }
}

// Initialization routine based on a stand map.
void StandLoader::executeiLandInitStand(int stand_id)
{
    prepareTreeExpressions();
    prepareLegacyPdfCdf();

    if (!mAdultSpeciesGrid.isValid() && mModel && mModel->heightGrid() && mModel->speciesSet()) {
        mAdultSpeciesGrid.setup(mModel->heightGrid()->metricRect(),
                                mModel->heightGrid()->cellsize(),
                                mModel->speciesSet()->count());
    }

    QVector<StandTreeJob> jobs(1);
    jobs[0].standId = stand_id;
    jobs[0].items = &mInitItems;
    jobs[0].seed = StandInitMath::mixStandSeed(static_cast<uint32_t>(RandomGenerator::randInt()), stand_id);

    const bool useWeighted = (mInitSpeciesGrid != nullptr) || (mInitHeightGrid != nullptr && !mHeightGridLegacyMode);
    bool hasDensityGt1 = false;
    if (!mInitSpeciesGrid) {
        for (const InitFileItem &it : std::as_const(mInitItems)) {
            if (it.density > 1.0) {
                hasDensityGt1 = true;
                break;
            }
        }
    }
    if (useWeighted && !hasDensityGt1)
        computeStandTreesWeighted(jobs[0]);
    else
        computeStandTreesLegacy(jobs[0]);

    commitPlacedTrees(jobs);
}

/// a (hacky) way of adding saplings of a certain age to a stand defined by 'stand_id'.
int StandLoader::loadSaplings(const QString &content, int stand_id, const QString &fileName)
{
    Q_UNUSED(fileName);
    const MapGrid *stand_grid;
    if (mCurrentMap)
        stand_grid = mCurrentMap; // if set
    else
        stand_grid = GlobalSettings::instance()->model()->standGrid(); // default

    QList<int> indices = stand_grid->gridIndices(stand_id); // list of 10x10m pixels
    if (indices.isEmpty()) {
        qDebug() << "stand" << stand_id << "not in project area. No init performed.";
        return -1;
    }
    double area_factor = stand_grid->area(stand_id) / cRUArea; // multiplier for grid (e.g. 2 if stand has area of 2 hectare)

    CSVFile init;
    init.loadFromString(content);
    int ispecies = init.columnIndex("species");
    int icount = init.columnIndex("count");
    int iheight = init.columnIndex("height");
    int iage = init.columnIndex("age");
    if (ispecies==-1 || icount==-1)
        throw IException("Error while loading saplings: columns 'species' or 'count' are missing!!");

    const SpeciesSet *set = GlobalSettings::instance()->model()->ru()->speciesSet();
    double height, age;
    int total = 0;
    for (int row=0;row<init.rowCount();++row) {
        int pxcount = qRound(init.value(row, icount).toDouble() * area_factor + 0.5);
        const Species *species = set->species(init.value(row, ispecies).toString());
        if (!species)
            throw IException(QString("Error while loading saplings: invalid species '%1'.").arg(init.value(row, ispecies).toString()));
        height = iheight==-1?0.05: init.value(row, iheight).toDouble();
        age = iage==-1?1:init.value(row,iage).toDouble();

        int misses = 0;
        int hits = 0;
        while (hits < pxcount) {
           int rnd_index = irandom(0, indices.count());
           QPoint offset=stand_grid->grid().indexOf(indices[rnd_index]);
           offset = offset * cPxPerHeight;
           int in_p = irandom(0, cPxPerHeight*cPxPerHeight);
           offset += QPoint(in_p / cPxPerHeight, in_p % cPxPerHeight);
           SaplingCell *sc = GlobalSettings::instance()->model()->saplings()->cell(offset);
           if (sc){
               if (sc->max_height()>height || sc->saplingOfSpecies(species->index())) {
                   misses++;
               } else {
                   hits++;
                   sc->addSapling(height, age, species->index());
                   sc->checkState();
               }
               if (misses > 3*pxcount) {
                   qDebug() << "tried to add" << pxcount << "saplings at stand" << stand_id << "but failed in finding enough free positions. Added" << hits << "and stopped.";
                   break;
               }
           }
        }
        total += hits;
    }
    return total;
}

void StandLoader::computeStandSaplings(SaplingStandJob &job) const
{
    const MapGrid *stand_grid = mCurrentMap ? mCurrentMap : mModel->standGrid();
    if (!stand_grid || !stand_grid->isValid(job.standId) || !mModel->saplings())
        return;

    QList<int> indices = stand_grid->gridIndices(job.standId);
    if (indices.isEmpty()) {
        qDebug() << "stand" << job.standId << "not in project area. No init performed.";
        return;
    }

    const CSVFile &init = *job.init;
    validateSaplingInitColumns(init);
    const int ispecies = init.columnIndex("species");
    const int icount = init.columnIndex("count");
    const int iheight = init.columnIndex("height");
    const int iheightfrom = init.columnIndex("height_from");
    const int iheightto = init.columnIndex("height_to");
    const int iage = init.columnIndex("age");
    const int itopage = init.columnIndex("age4m");
    const int iminlif = init.columnIndex("min_lif");

    const SpeciesSet *set = mModel->speciesSet();
    if (!set)
        return;

    const int M = indices.size();
    const double area_factor = stand_grid->area(job.standId) / cRUArea;
    std::mt19937 rng(job.seed);

    QVector<QPoint> pixelOffsets;
    pixelOffsets.reserve(M);
    std::vector<float> pixelHMax(static_cast<size_t>(M), -1.f);
    std::vector<float> hgvHeight(static_cast<size_t>(M), 0.f);
    QVector<SaplingCell*> sapCells(M * 25, nullptr);
    std::vector<float> lifVals(static_cast<size_t>(M * 25), 1.0f);

    float standTopH = mStandTopHeights.value(job.standId, 0.f);
    const HeightGrid *hg = mModel->heightGrid();
    const FloatGrid *lifGrid = mModel->grid();
    Saplings *saplings = mModel->saplings();

    for (int j = 0; j < M; ++j) {
        QPoint px10m = stand_grid->grid().indexOf(indices[j]);
        pixelOffsets.push_back(px10m);
        if (mInitHeightGrid)
            pixelHMax[static_cast<size_t>(j)] = mInitHeightGrid->valueAtIndex(px10m);
        if (hg && hg->isIndexValid(px10m)) {
            float h = hg->constValueAtIndex(px10m).height;
            hgvHeight[static_cast<size_t>(j)] = h;
            if (h > standTopH)
                standTopH = h;
        }
        const QPoint base2m = px10m * cPxPerHeight;
        for (int q = 0; q < 25; ++q) {
            QPoint pos2m = base2m + QPoint(q / cPxPerHeight, q % cPxPerHeight);
            sapCells[j * 25 + q] = saplings->cell(pos2m, true, nullptr);
            if (lifGrid && lifGrid->isIndexValid(pos2m))
                lifVals[static_cast<size_t>(j * 25 + q)] = lifGrid->constValueAtIndex(pos2m);
        }
    }

    // Collect distinct sapling species and fallback top height (for bare regeneration stands).
    QVector<int> standSpeciesIndices;
    QHash<int, int> globalToLocalSp;
    float maxSapRowH = 0.f;
    for (int row : job.rows) {
        const Species *species = set->species(init.value(row, ispecies).toString());
        if (!species)
            throw IException(QString("Error while loading saplings: invalid species '%1'.").arg(init.value(row, ispecies).toString()));
        if (!globalToLocalSp.contains(species->index())) {
            globalToLocalSp.insert(species->index(), standSpeciesIndices.size());
            standSpeciesIndices.push_back(species->index());
        }
        float rowMaxH = (iheightto != -1) ? static_cast<float>(init.value(row, iheightto).toDouble())
                                          : static_cast<float>(iheight == -1 ? 0.05 : init.value(row, iheight).toDouble());
        if (rowMaxH > maxSapRowH)
            maxSapRowH = rowMaxH;
    }
    if (standTopH <= 0.f)
        standTopH = maxSapRowH;

    std::vector<float> standRawScores;
    if (mInitSpeciesGrid) {
        mInitSpeciesGrid->computeStandScores(pixelOffsets, standSpeciesIndices, mNormalizeOrphanClasses, standRawScores);
    }

    std::vector<double> cellW(static_cast<size_t>(M * 25), 0.0);
    std::vector<double> sumCellW(static_cast<size_t>(M), 0.0);
    std::vector<double> mult10m(static_cast<size_t>(M), 1.0);
    SumTree sumTree(M);

    for (int row : job.rows) {
        const double targetStems = init.value(row, icount).toDouble() * area_factor;
        const Species *species = set->species(init.value(row, ispecies).toString());
        const int spIdx = species->index();
        const int localSp = globalToLocalSp.value(spIdx);

        double height = (iheight == -1) ? 0.05 : init.value(row, iheight).toDouble();
        const double row_age = (iage == -1) ? 1.0 : init.value(row, iage).toDouble();
        const double age4m = (itopage == -1) ? 10.0 : init.value(row, itopage).toDouble();
        const double height_from = (iheightfrom == -1) ? -1.0 : init.value(row, iheightfrom).toDouble();
        const double height_to = (iheightto == -1) ? -1.0 : init.value(row, iheightto).toDouble();
        const double min_lif = (iminlif == -1) ? 1.0 : init.value(row, iminlif).toDouble();
        const double hMid = (iheightfrom != -1) ? 0.5 * (height_from + height_to) : height;

        // Build per-2m-cell and per-10m-pixel weights.
        for (int j = 0; j < M; ++j) {
            double sW = 0.0;
            const double hgvH = static_cast<double>(hgvHeight[static_cast<size_t>(j)]);
            const bool hasCanopyAbove = (hgvH > cSapHeight);
            const int base25 = j * 25;

            for (int q = 0; q < 25; ++q) {
                SaplingCell *sc = sapCells[base25 + q];
                if (!sc || sc->state() == SaplingCell::ECellState::CellInvalid
                    || sc->saplingOfSpecies(spIdx) || sc->free_index() == -1) {
                    cellW[static_cast<size_t>(base25 + q)] = 0.0;
                    continue;
                }
                const double lifVal = static_cast<double>(lifVals[static_cast<size_t>(base25 + q)]);
                const double lifCorr = hasCanopyAbove ? set->LRIcorrection(lifVal, cSapHeight / hgvH) : lifVal;
                double w = mSaplingLightResponse
                               ? std::max(0.0, mSaplingLightResponse->calculate(species->lightResponse(lifCorr)))
                               : 1.0;
                if (min_lif < 1.0 && lifVal <= min_lif)
                    w *= 0.01;
                cellW[static_cast<size_t>(base25 + q)] = w;
                sW += w;
            }
            sumCellW[static_cast<size_t>(j)] = sW;

            const double wSeed = mAdultSpeciesGrid.seedWeight(pixelOffsets[j], spIdx, mSaplingSeedWeight);
            const double wH = (mInitHeightGrid && !mHeightGridLegacyMode)
                                  ? StandInitMath::saplingHeightWeight(hMid, pixelHMax[static_cast<size_t>(j)], mHeightGridResponse.get())
                                  : 1.0;
            double wS = 1.0;
            if (mInitSpeciesGrid && (hMid >= 1.5 || standTopH <= cSapHeight)) {
                double relH = 1.0;
                if (mInitHeightGrid && pixelHMax[static_cast<size_t>(j)] > 0.f)
                    relH = hMid / static_cast<double>(pixelHMax[static_cast<size_t>(j)]);
                else if (standTopH > 0.f)
                    relH = hMid / static_cast<double>(standTopH);
                const double rawSp = static_cast<double>(standRawScores[static_cast<size_t>(localSp * M + j)]);
                wS = StandInitMath::canopyAttenuatedSpeciesScore(rawSp, relH, mCanopyWeightResponse.get(), mSpeciesWeight);
            }

            mult10m[static_cast<size_t>(j)] = wSeed * wH * wS;
            sumTree.setLeaf(j, sW * mult10m[static_cast<size_t>(j)]);
        }
        sumTree.build();

        // Guard if multipliers zeroed out all pixels that still have free eligible 2m cells (e.g. seedSourceWeight=0 with no adults).
        if (sumTree.total() <= 0.0) {
            for (int j = 0; j < M; ++j) {
                if (sumCellW[static_cast<size_t>(j)] <= 0.0) {
                    double cnt = 0.0;
                    const int base25 = j * 25;
                    for (int q = 0; q < 25; ++q) {
                        SaplingCell *sc = sapCells[base25 + q];
                        if (sc && sc->state() != SaplingCell::ECellState::CellInvalid
                            && !sc->saplingOfSpecies(spIdx) && sc->free_index() != -1) {
                            cellW[static_cast<size_t>(base25 + q)] = 1.0;
                            cnt += 1.0;
                        }
                    }
                    sumCellW[static_cast<size_t>(j)] = cnt;
                }
                mult10m[static_cast<size_t>(j)] = 1.0;
                sumTree.setLeaf(j, sumCellW[static_cast<size_t>(j)]);
            }
            sumTree.build();
        }

        double hits = 0.0;
        int nAdded = 0;
        while (hits < targetStems && sumTree.total() > 0.0) {
            const int j = sumTree.sample(sampleUniform01(rng));
            const int base25 = j * 25;
            const double sW = sumCellW[static_cast<size_t>(j)];
            if (sW <= 0.0) {
                sumTree.update(j, 0.0);
                continue;
            }

            const double target = sampleUniform01(rng) * sW;
            double acc = 0.0;
            int chosenQ = -1;
            int lastValidQ = -1;
            for (int q = 0; q < 25; ++q) {
                double w = cellW[static_cast<size_t>(base25 + q)];
                if (w > 0.0) {
                    lastValidQ = q;
                    acc += w;
                    if (acc >= target) {
                        chosenQ = q;
                        break;
                    }
                }
            }
            if (chosenQ < 0)
                chosenQ = lastValidQ;
            if (chosenQ < 0) {
                sumCellW[static_cast<size_t>(j)] = 0.0;
                sumTree.update(j, 0.0);
                continue;
            }

            double h = height;
            double age = row_age;
            if (iheightfrom != -1) {
                h = limit(height_from + sampleUniform01(rng) * (height_to - height_from), 0.05, cSapHeight);
                if (age <= 1.0)
                    age = qMax(qRound(h / cSapHeight * age4m), 1);
            }

            SaplingCell *sc = sapCells[base25 + chosenQ];
            if (SaplingTree *st = sc->addSapling(static_cast<float>(h), static_cast<int>(age), spIdx)) {
                double nRepr = species->saplingGrowthParameters().representedStemNumberH(st->height);
                hits += StandInitMath::cappedRepresentedStemsPerCell(nRepr, mSaplingMaxReprStems);
                ++nAdded;
            }

            // Mark cell ineligible for this species and recompute pixel sum drift-free.
            cellW[static_cast<size_t>(base25 + chosenQ)] = 0.0;
            double newSum = 0.0;
            for (int q = 0; q < 25; ++q)
                newSum += cellW[static_cast<size_t>(base25 + q)];
            sumCellW[static_cast<size_t>(j)] = newSum;
            sumTree.update(j, newSum * mult10m[static_cast<size_t>(j)]);
        }

        job.totalTarget += targetStems;
        job.cohortsAdded += nAdded;
        if (hits < targetStems) {
            qDebug() << "tried to add" << targetStems << "saplings of species" << species->id()
                     << "to stand" << job.standId << "but failed in finding enough free positions. Added"
                     << nAdded << "cohorts (Nrepr=" << hits << ") and stopped.";
        }
    }

    // Update cell states (CellFree / CellFull) for Year 1 establishment.
    for (SaplingCell *sc : std::as_const(sapCells)) {
        if (sc)
            sc->checkState();
    }
}

int StandLoader::loadSaplingsLIF(int stand_id, const CSVFile &init, int low_index, int high_index)
{
    const MapGrid *stand_grid = mCurrentMap ? mCurrentMap : GlobalSettings::instance()->model()->standGrid();
    if (!stand_grid || !stand_grid->isValid(stand_id) || !GlobalSettings::instance()->model()->saplings())
        return 0;

    prepareSaplingOptions();

    SaplingStandJob job;
    job.standId = stand_id;
    job.init = &init;
    job.seed = StandInitMath::mixStandSeed(static_cast<uint32_t>(RandomGenerator::randInt()), stand_id);
    for (int row = low_index; row <= high_index; ++row)
        job.rows.push_back(row);

    computeStandSaplings(job);

    if (init.columnIndex("grass_cover") > -1 && mModel->grassCover() && mModel->grassCover()->enabled()) {
        int grass_cover_value = init.value(low_index, "grass_cover").toInt();
        if (grass_cover_value < 0 || grass_cover_value > 100)
            throw IException(QString("The grass cover percentage (column 'grass_cover') for stand '%1' is '%2', which is invalid (expected: 0-100)").arg(stand_id).arg(grass_cover_value));
        QList<int> indices = stand_grid->gridIndices(stand_id);
        QVector<float*> lif_ptrs;
        lif_ptrs.reserve(indices.size() * cPxPerHeight * cPxPerHeight);
        for (int gridIdx : std::as_const(indices)) {
            QPoint offset = stand_grid->grid().indexOf(gridIdx) * cPxPerHeight;
            for (int y = 0; y < cPxPerHeight; ++y)
                for (int x = 0; x < cPxPerHeight; ++x)
                    lif_ptrs.push_back(mModel->grid()->ptr(offset.x() + x, offset.y() + y));
        }
        mModel->grassCover()->setInitialValues(lif_ptrs, grass_cover_value);
    }

    return static_cast<int>(job.totalTarget);
}
