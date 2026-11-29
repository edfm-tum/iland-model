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

#include "test_standloader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QThreadPool>
#include <QtTest/QtTest>
#include <algorithm>
#include <cmath>
#include <random>
#include <tuple>
#include <vector>

#include "csvfile.h"
#include "exception.h"
#include "expression.h"
#include "globalsettings.h"
#include "grid.h"
#include "mapgrid.h"
#include "model.h"
#include "modelcontroller.h"
#include "randomgenerator.h"
#include "resourceunit.h"
#include "saplings.h"
#include "species.h"
#include "standinitgrids.h"
#include "standloader.h"
#include "tree.h"

namespace {

QString findFixtureDir()
{
    const QString relPath = QStringLiteral("tests/fixtures/bgd_mini");
    const QStringList roots = {
        QDir::currentPath(),
        QCoreApplication::applicationDirPath(),
        QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
    };
    for (const QString &root : roots) {
        QDir d(root);
        for (int up = 0; up < 6; ++up) {
            if (d.exists(relPath))
                return QFileInfo(d.filePath(relPath)).canonicalFilePath();
            if (!d.cdUp())
                break;
        }
    }
    return QString();
}

void writeText(const QString &path, const QString &text)
{
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text), qPrintable(path));
    QTextStream ts(&f);
    ts << text;
}

struct TreeRecord {
    int ruIdx;
    int x;
    int y;
    QString sp;
    float dbh;
    float height;
    bool operator==(const TreeRecord &o) const {
        return ruIdx == o.ruIdx && x == o.x && y == o.y && sp == o.sp
               && std::abs(dbh - o.dbh) < 1e-6f && std::abs(height - o.height) < 1e-6f;
    }
    bool operator<(const TreeRecord &o) const {
        return std::tie(ruIdx, x, y, sp, dbh, height) < std::tie(o.ruIdx, o.x, o.y, o.sp, o.dbh, o.height);
    }
};

struct SapRecord {
    int ruIdx;
    int cellIdx;
    int spIdx;
    float height;
    int age;
    bool operator==(const SapRecord &o) const {
        return ruIdx == o.ruIdx && cellIdx == o.cellIdx && spIdx == o.spIdx
               && std::abs(height - o.height) < 1e-6f && age == o.age;
    }
    bool operator<(const SapRecord &o) const {
        return std::tie(ruIdx, cellIdx, spIdx, height, age) < std::tie(o.ruIdx, o.cellIdx, o.spIdx, o.height, o.age);
    }
};

} // namespace

void TestStandLoader::testSumTreeSamplingAndUpdate()
{
    SumTree st(4);
    st.setLeaf(0, 1.0);
    st.setLeaf(1, 0.25);
    st.setLeaf(2, 1e-6);
    st.setLeaf(3, 0.0);
    st.build();

    QVERIFY(std::abs(st.total() - 1.250001) < 1e-12);

    std::mt19937 rng(12345);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    int counts[4] = {0, 0, 0, 0};
    const int N = 50000;
    for (int i = 0; i < N; ++i) {
        int idx = st.sample(u01(rng));
        QVERIFY(idx >= 0 && idx < 4);
        ++counts[idx];
    }
    // Zero-weight leaf must never be chosen
    QCOMPARE(counts[3], 0);
    double f0 = static_cast<double>(counts[0]) / N;
    double f1 = static_cast<double>(counts[1]) / N;
    QVERIFY2(std::abs(f0 - 0.8) < 0.01, qPrintable(QString::number(f0)));
    QVERIFY2(std::abs(f1 - 0.2) < 0.01, qPrintable(QString::number(f1)));

    // Single positive leaf with zero trailing siblings: extreme u01 must never hit 0-leaf
    SumTree singlePos(4);
    singlePos.setLeaf(0, 1.0);
    singlePos.setLeaf(1, 0.0);
    singlePos.setLeaf(2, 0.0);
    singlePos.setLeaf(3, 0.0);
    singlePos.build();
    QCOMPARE(singlePos.sample(0.0), 0);
    QCOMPARE(singlePos.sample(0.999999999999), 0);

    // Drift-free updates over 1,000 modifications
    for (int step = 0; step < 1000; ++step) {
        st.update(step % 4, 0.1 + 0.07 * (step % 5));
    }
    double updatedTotal = st.total();
    st.build();
    QVERIFY(std::abs(updatedTotal - st.total()) < 1e-12);

    // All-zero SumTree safe handling
    SumTree empty(3);
    empty.build();
    QCOMPARE(empty.total(), 0.0);
    QCOMPARE(empty.sample(0.5), 0);
}

void TestStandLoader::testSpeciesMappingAndOrphanNormalization()
{
    const QVector<QPair<QString, bool>> speciesInfo = {
        {QStringLiteral("piab"), true},   // 0
        {QStringLiteral("fasy"), false},  // 1
        {QStringLiteral("pisy"), true},   // 2
        {QStringLiteral("acps"), false}   // 3
    };

    const QString csv = QStringLiteral(
        "species;spruce;beech;pine;oak\n"
        "code;1;3;5;4\n"
        "piab;1.0;0.05;0.30;0.05\n"
        "fasy;0.05;1.0;0.05;0.30\n"
        "extra_unused;0.5;0.5;0.5;0.5\n"
        "*conifer;0.40;0.05;0.80;0.05\n"
        "*broadleaved;0.05;0.40;0.05;0.80\n"
    );

    InitSpeciesGrid sg;
    sg.loadMappingFromContent(csv, speciesInfo, QStringLiteral("test_map.csv"));
    QCOMPARE(sg.classCount(), 4);
    QCOMPARE(sg.speciesCount(), 4);

    // Build a 4x1 categorical code grid: [spruce(1), oak(4), pine(5), NoData(-9999)]
    Grid<int> codeGrid(10.f, 4, 1);
    codeGrid.valueAtIndex(0, 0) = 1;
    codeGrid.valueAtIndex(1, 0) = 4;
    codeGrid.valueAtIndex(2, 0) = 5;
    codeGrid.valueAtIndex(3, 0) = -9999;
    sg.setupFromCodeGrid(codeGrid);
    QVERIFY(sg.isValid());

    const QVector<QPoint> px = {QPoint(0, 0), QPoint(1, 0), QPoint(2, 0), QPoint(3, 0)};

    // 1. Pure piab stand: orphan normalization promotes oak(0.05) and pine(0.30) to 1.0,
    // avoiding artificial holes on misclassified RS pixels; NoData equals classified mean (1.0).
    std::vector<float> scores;
    sg.computeStandScores(px, {0}, true, scores);
    QCOMPARE(scores.size(), size_t(4));
    QVERIFY(std::abs(scores[0] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[1] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[2] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[3] - 1.0f) < 1e-5f);

    // Without orphan normalization: raw values retained, NoData gets mean of classified pixels
    sg.computeStandScores(px, {0}, false, scores);
    QVERIFY(std::abs(scores[0] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[1] - 0.05f) < 1e-5f);
    QVERIFY(std::abs(scores[2] - 0.30f) < 1e-5f);
    const float expectedMean = (1.0f + 0.05f + 0.30f) / 3.0f;
    QVERIFY(std::abs(scores[3] - expectedMean) < 1e-5f);

    // 2. Mixed piab(0) + fasy(1) stand on [spruce(1), pine(5), NoData(-9999)]:
    // On orphan pine(5), max is piab=0.30 -> piab becomes 1.0, fasy becomes 0.05/0.30 = 1/6.
    const QVector<QPoint> px2 = {QPoint(0, 0), QPoint(2, 0), QPoint(3, 0)};
    sg.computeStandScores(px2, {0, 1}, true, scores);
    QCOMPARE(scores.size(), size_t(6));
    // piab row (0..2)
    QVERIFY(std::abs(scores[0] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[1] - 1.0f) < 1e-5f);
    QVERIFY(std::abs(scores[2] - 1.0f) < 1e-5f);
    // fasy row (3..5)
    QVERIFY(std::abs(scores[3] - 0.05f) < 1e-5f);
    QVERIFY(std::abs(scores[4] - (0.05f / 0.30f)) < 1e-5f);
    QVERIFY(std::abs(scores[5] - (0.05f + 0.05f / 0.30f) * 0.5f) < 1e-5f);

    // 3. Fallback rows work for pisy(2, conifer) and acps(3, broadleaved)
    sg.computeStandScores({QPoint(2, 0), QPoint(1, 0)}, {2, 3}, false, scores);
    QVERIFY(std::abs(scores[0] - 0.80f) < 1e-5f); // pisy on pine
    QVERIFY(std::abs(scores[1] - 0.05f) < 1e-5f); // pisy on oak
    QVERIFY(std::abs(scores[2] - 0.05f) < 1e-5f); // acps on pine
    QVERIFY(std::abs(scores[3] - 0.80f) < 1e-5f); // acps on oak

    // All-zero orphan class (birch=6 with 0 affinity for every stand species) normalizes to 1.0 when enabled
    {
        const QString csvZero = QStringLiteral(
            "species;spruce;birch\n"
            "code;1;6\n"
            "piab;1.0;0.0\n"
            "fasy;0.05;0.0\n"
            "*conifer;0.4;0.0\n"
            "*broadleaved;0.05;0.0\n"
        );
        InitSpeciesGrid sgZero;
        sgZero.loadMappingFromContent(csvZero, speciesInfo, QStringLiteral("zero_orphan.csv"));
        Grid<int> zeroCodeGrid(10.f, 2, 1);
        zeroCodeGrid.valueAtIndex(0, 0) = 1;
        zeroCodeGrid.valueAtIndex(1, 0) = 6;
        sgZero.setupFromCodeGrid(zeroCodeGrid);
        const QVector<QPoint> pxZ = {QPoint(0, 0), QPoint(1, 0)};
        std::vector<float> zScores;
        sgZero.computeStandScores(pxZ, {0, 1}, true, zScores);
        QVERIFY(std::abs(zScores[0] - 1.0f) < 1e-5f);
        QVERIFY(std::abs(zScores[1] - 1.0f) < 1e-5f); // piab on all-zero birch -> neutral 1.0
        QVERIFY(std::abs(zScores[2] - 0.05f) < 1e-5f);
        QVERIFY(std::abs(zScores[3] - 1.0f) < 1e-5f); // fasy on all-zero birch -> neutral 1.0
        sgZero.computeStandScores(pxZ, {0, 1}, false, zScores);
        QVERIFY(std::abs(zScores[1] - 0.0f) < 1e-5f);
        QVERIFY(std::abs(zScores[3] - 0.0f) < 1e-5f);
    }

    // Missing species without fallback must throw IException
    const QString incompleteCsv = QStringLiteral(
        "species;spruce\n"
        "code;1\n"
        "piab;1.0\n"
    );
    InitSpeciesGrid sgBad;
    QVERIFY_THROWS_EXCEPTION(IException, sgBad.loadMappingFromContent(incompleteCsv, speciesInfo));
}

void TestStandLoader::testHeightTailAndCanopyAttenuation()
{
    Expression fitExpr(QStringLiteral("polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)"));
    fitExpr.setStrict(false);
    fitExpr.parse();
    fitExpr.linearize(0., 2.);
    fitExpr.calculate(0.);

    bool fb = false;
    double wExact = StandInitMath::heightFitWeight(30.0, 30.0, &fitExpr, fb);
    QVERIFY(!fb);
    QVERIFY(std::abs(wExact - 1.0) < 1e-6);

    // 50% above CHM (30m tree on 20m CHM -> rel = 1.5) uses soft upper shoulder
    double w20 = StandInitMath::heightFitWeight(30.0, 20.0, &fitExpr, fb);
    QVERIFY(!fb);
    QVERIFY(std::abs(w20 - 0.05) < 1e-4);

    // Beyond 1.75x (30m tree on 15m CHM -> rel = 2.0) triggers tail fallback
    double w15 = StandInitMath::heightFitWeight(30.0, 15.0, &fitExpr, fb);
    QVERIFY(fb);
    QVERIFY(w15 > 0.0 && w15 < 0.01);

    // 10m CHM (rel = 3.0) gets exponentially lower weight than 15m CHM
    double w10 = StandInitMath::heightFitWeight(30.0, 10.0, &fitExpr, fb);
    QVERIFY(fb);
    QVERIFY(w10 > 0.0 && w10 < w15 * 0.05);

    // Open gap (hMax == 0) gets tiny gap floor; NoData (hMax < 0) stays 1.0
    double wGap = StandInitMath::heightFitWeight(30.0, 0.0, &fitExpr, fb);
    QVERIFY(fb);
    QVERIFY(std::abs(wGap - 1e-6) < 1e-12);
    QVERIFY(wGap < w10);

    double wNoData = StandInitMath::heightFitWeight(30.0, -1.0, &fitExpr, fb);
    QVERIFY(!fb);
    QVERIFY(std::abs(wNoData - 1.0) < 1e-12);

    // Canopy visibility attenuation + speciesWeight scaling (mismatch floor = 1 - speciesWeight)
    Expression canopyExpr(QStringLiteral("polygon(x, 0.3,0, 0.7,1)"));
    canopyExpr.setStrict(false);
    canopyExpr.parse();
    canopyExpr.linearize(0., 1.5);
    canopyExpr.calculate(0.);

    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.05, 0.9, &canopyExpr) - 0.05) < 1e-6);
    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.05, 0.5, &canopyExpr) - 0.525) < 1e-4);
    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.05, 0.2, &canopyExpr) - 1.0) < 1e-6);

    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.0, 0.9, &canopyExpr, 0.98) - 0.02) < 1e-6);
    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.0, 0.9, &canopyExpr, 0.5) - 0.5) < 1e-6);
    QVERIFY(std::abs(StandInitMath::canopyAttenuatedSpeciesScore(0.0, 0.9, &canopyExpr, 0.0) - 1.0) < 1e-6);

    // 33m beech on 32m spruce-mismatch pixel (good height, w=0.98 floor 0.02) must outweigh
    // 33m beech on 12m exact-beech pixel (height fallback tail)
    bool fbTall = false, fbShort = false;
    double wTallMismatch = StandInitMath::heightFitWeight(33.0, 32.0, &fitExpr, fbTall)
                           * StandInitMath::canopyAttenuatedSpeciesScore(0.0, 33.0 / 32.0, &canopyExpr, 0.98);
    double wShortExact = StandInitMath::heightFitWeight(33.0, 12.0, &fitExpr, fbShort)
                         * StandInitMath::canopyAttenuatedSpeciesScore(1.0, 33.0 / 12.0, &canopyExpr, 0.98);
    QVERIFY(!fbTall);
    QVERIFY(fbShort);
    QVERIFY2(wTallMismatch > 100.0 * wShortExact,
             qPrintable(QString("wTallMismatch=%1 wShortExact=%2").arg(wTallMismatch).arg(wShortExact)));

    // Robust standTopHeight (h_100) immune to abundant understory
    std::vector<float> h1ha;
    for (int i = 0; i < 100; ++i) h1ha.push_back(30.0f);
    for (int i = 0; i < 400; ++i) h1ha.push_back(8.0f);
    QVERIFY(std::abs(StandInitMath::standTopHeight(h1ha, 1.0) - 30.0) < 1e-5);

    // Sparse stand (20 trees/ha -> 0.2 * 20 = 4 tallest trees)
    std::vector<float> hSparse(20, 10.0f);
    for (int i = 0; i < 4; ++i) hSparse[static_cast<size_t>(i)] = 25.0f;
    QVERIFY(std::abs(StandInitMath::standTopHeight(hSparse, 1.0) - 25.0) < 1e-5);
}

void TestStandLoader::testReinekeStockingAndSaplingHelpers()
{
    QVERIFY(std::abs(StandInitMath::adultReinekeR(1.0) - 800.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::adultReinekeR(3.0) - 1000.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::adultReinekeR(5.0) - 1200.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::adultReinekeR(0.0) - 800.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::adultReinekeR(7.0) - 1200.0) < 1e-9);

    double lOne = StandInitMath::reinekeLoad(25.0, StandInitMath::adultReinekeR(3.0));
    // 1 tree of dbh=25cm on 0.01 ha when adultR=1000/ha -> 1/10 = 0.1 load
    QVERIFY(std::abs(lOne - 0.1) < 1e-9);
    QVERIFY(StandInitMath::reinekeLoad(25.0, StandInitMath::adultReinekeR(1.0))
            > StandInitMath::reinekeLoad(25.0, StandInitMath::adultReinekeR(5.0)));

    // Stocking weight: dispersed > 0 decreases monotonically; neutral = 1 up to lMax then decays
    QVERIFY(StandInitMath::stockingWeight(0.5, 0.8, 1.2) < StandInitMath::stockingWeight(0.1, 0.8, 1.2));
    QVERIFY(std::abs(StandInitMath::stockingWeight(0.8, 0.0, 1.2) - 1.0) < 1e-12);
    QVERIFY(StandInitMath::stockingWeight(1.8, 0.0, 1.2) < 0.2);

    // Clumped < 0 increases up to lMax then drops past lMax
    double wClump0 = StandInitMath::stockingWeight(0.0, -1.0, 1.2);
    double wClump1 = StandInitMath::stockingWeight(1.0, -1.0, 1.2);
    double wClumpOver = StandInitMath::stockingWeight(2.5, -1.0, 1.2);
    QVERIFY(wClump1 > wClump0);
    QVERIFY(wClumpOver < wClump1);

    // AdultSpeciesGrid 3x3 neighborhood + multi-word (>64 species) bitmask
    AdultSpeciesGrid ag;
    ag.setup(QRectF(0., 0., 100., 100.), 10., 80);
    QVERIFY(ag.isValid());
    ag.mark(QPoint(5, 5), 0);
    ag.mark(QPoint(2, 2), 70);
    QVERIFY(std::abs(ag.seedWeight(QPoint(5, 5), 0, 0.45) - 1.0) < 1e-9);
    QVERIFY(std::abs(ag.seedWeight(QPoint(6, 4), 0, 0.45) - (0.45 + 0.55 * 0.55)) < 1e-9);
    QVERIFY(std::abs(ag.seedWeight(QPoint(8, 8), 0, 0.45) - 0.45) < 1e-9);
    QVERIFY(std::abs(ag.seedWeight(QPoint(8, 8), 0, 1.0) - 1.0) < 1e-9);
    QVERIFY(std::abs(ag.seedWeight(QPoint(2, 2), 70, 0.45) - 1.0) < 1e-9);
    QVERIFY(std::abs(ag.seedWeight(QPoint(3, 2), 70, 0.45) - (0.45 + 0.55 * 0.55)) < 1e-9);

    // Sapling Reineke cap: 10000 stems/ha -> 4.0 stems per 2x2m cell max
    QVERIFY(std::abs(StandInitMath::cappedRepresentedStemsPerCell(400.0, 10000.0) - 4.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::cappedRepresentedStemsPerCell(3.0, 10000.0) - 3.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::cappedRepresentedStemsPerCell(0.4, 10000.0) - 1.0) < 1e-9);
    QVERIFY(std::abs(StandInitMath::cappedRepresentedStemsPerCell(400.0, 0.0) - 400.0) < 1e-9);
}

void TestStandLoader::testEndToEndAndParallelDeterminism()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY2(!fixtureDir.isEmpty(), "Could not locate tests/fixtures/bgd_mini");

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QDir(tmpDir.path()).mkdir(QStringLiteral("output"));
    QDir(tmpDir.path()).mkdir(QStringLiteral("temp"));

    // Build synthetic 40x20 10m height_grid.asc and species_grid.asc matching bgd_mini stand_grid.asc
    // Stand grid has stands 1..6 across 40 cols x 20 rows (400m x 200m).
    // Row 0..19 in ESRI ASCII: row 0 is North (y=190..200), row 19 is South (y=0..10).
    MapGrid standGrid;
    // Load stand_grid.asc directly via GisGrid to know exact stand_id per cell
    Grid<int> sgRaw;
    QVERIFY(sgRaw.loadGridFromFile(fixtureDir + QStringLiteral("/gis/stand_grid.asc")));
    QCOMPARE(sgRaw.sizeX(), 40);
    QCOMPARE(sgRaw.sizeY(), 20);

    QString heightAsc = QStringLiteral("ncols 40\nnrows 20\nxllcorner 0\nyllcorner 0\ncellsize 10\nNODATA_value -9999\n");
    QString spAsc = heightAsc;

    // Codes: 1=piab, 2=fasy, 3=oak (orphan in stand 2), 4=bepe
    for (int row = 19; row >= 0; --row) {
        QStringList hLine;
        QStringList sLine;
        for (int col = 0; col < 40; ++col) {
            int sid = sgRaw.constValueAtIndex(col, row);
            double hVal = 28.0;
            int sCode = 1;
            if (sid == 1) {
                // West cols (<8) = 28m piab; East cols (>=8, <14) = 28m fasy; rightmost/south strip (row<3) = 0m open gap
                if (row < 3) {
                    hVal = 0.0;
                    sCode = 4;
                } else if (col < 8) {
                    hVal = 28.0;
                    sCode = 1;
                } else {
                    hVal = 28.0;
                    sCode = 2;
                }
            } else if (sid == 2) {
                // Pure piab stand with half misclassified as oak(3) to test orphan normalization
                hVal = 26.0;
                sCode = (col % 2 == 0) ? 1 : 3;
            } else if (sid == 3) {
                // Max CHM height 22m (lower than 35m trees) + 0m gaps to test exponential tail fallback
                hVal = (row % 3 == 0) ? 0.0 : 22.0;
                sCode = 1;
            } else {
                hVal = (col % 4 == 0) ? 0.0 : 24.0;
                sCode = (col % 3 == 0) ? 2 : 1;
            }
            hLine << QString::number(hVal, 'f', 1);
            sLine << QString::number(sCode);
        }
        heightAsc += hLine.join(' ') + '\n';
        spAsc += sLine.join(' ') + '\n';
    }
    writeText(tmpDir.filePath(QStringLiteral("height_grid.asc")), heightAsc);
    writeText(tmpDir.filePath(QStringLiteral("species_grid.asc")), spAsc);

    const QString mappingCsv = QStringLiteral(
        "species;piab;fasy;oak;bepe\n"
        "code;1;2;3;4\n"
        "piab;1.0;0.05;0.05;0.05\n"
        "fasy;0.05;1.0;0.30;0.25\n"
        "bepe;0.05;0.25;0.25;1.0\n"
        "*conifer;0.40;0.05;0.05;0.05\n"
        "*broadleaved;0.05;0.40;0.40;0.40\n"
    );
    writeText(tmpDir.filePath(QStringLiteral("species_mapping.csv")), mappingCsv);

    // Create standgrid tree init CSV for all 6 stands (>3 stands -> triggers ThreadRunner parallel execution)
    const QString initTreesCsv = QStringLiteral(
        "stand_id;species;count;dbh_from;dbh_to;hd;age;density\n"
        "1;piab;180;38;42;70;90;0\n"
        "1;fasy;180;38;42;70;90;0\n"
        "1;fasy;200;10;14;70;30;0\n"
        "2;piab;220;34;38;70;80;0.5\n"
        "3;piab;120;48;52;70;110;0\n"
        "4;piab;150;32;36;70;75;0\n"
        "5;fasy;150;32;36;70;75;0\n"
        "6;piab;150;32;36;70;75;0\n"
    );
    writeText(tmpDir.filePath(QStringLiteral("stand_trees.csv")), initTreesCsv);

    // Saplings: stand 1 gets shade-tolerant fasy and light-demanding bepe + small 0.25m seedlings
    const QString initSaplingsCsv = QStringLiteral(
        "stand_id;species;count;height_from;height_to;age;age4m\n"
        "1;fasy;1800;1.5;3.0;0;12\n"
        "1;bepe;1800;1.5;3.0;0;10\n"
        "2;fasy;8000;0.20;0.35;0;12\n"
        "3;piab;1200;0.8;2.0;0;14\n"
        "4;fasy;1000;0.8;2.0;0;12\n"
        "5;piab;1000;0.8;2.0;0;14\n"
        "6;fasy;1000;0.8;2.0;0;12\n"
    );
    writeText(tmpDir.filePath(QStringLiteral("stand_saplings.csv")), initSaplingsCsv);

    // Load bgd_mini project.xml and rewrite paths + initialization settings into tmpDir XML
    QString baseXml;
    {
        QFile f(fixtureDir + QStringLiteral("/project.xml"));
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        baseXml = QString::fromUtf8(f.readAll());
    }

    auto makeProjectXml = [&](const QString &name, bool multithreading, int threads, const QString &outDb, bool legacyHeightMode = false) -> QString {
        QString xml = baseXml;
        xml.replace(QStringLiteral("<home></home>"), QStringLiteral("<home>%1</home>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<database>database</database>"), QStringLiteral("<database>%1/database</database>").arg(fixtureDir));
        xml.replace(QStringLiteral("<lip>lip</lip>"), QStringLiteral("<lip>%1/lip</lip>").arg(fixtureDir));
        xml.replace(QStringLiteral("<init>init</init>"), QStringLiteral("<init>%1</init>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<output>output</output>"), QStringLiteral("<output>%1/output</output>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<out>bgd_mini_out.sqlite</out>"), QStringLiteral("<out>%1</out>").arg(outDb));
        xml.replace(QStringLiteral("<logTarget>file</logTarget>"), QStringLiteral("<logTarget>console</logTarget>"));
        xml.replace(QStringLiteral("<multithreading>false</multithreading>"),
                    QStringLiteral("<multithreading>%1</multithreading>").arg(multithreading ? QStringLiteral("true") : QStringLiteral("false")));
        xml.replace(QStringLiteral("<threadCount>1</threadCount>"),
                    QStringLiteral("<threadCount>%1</threadCount>").arg(threads));
        xml.replace(QStringLiteral("<randomSeed>12345</randomSeed>"),
                    QStringLiteral("<randomSeed>4242</randomSeed>"));
        xml.replace(QStringLiteral("<environmentEnabled>true</environmentEnabled>"),
                    QStringLiteral("<environmentEnabled>false</environmentEnabled>"));
        xml.replace(QStringLiteral("<fileName>gis/stand_grid.asc</fileName>"),
                    QStringLiteral("<fileName>%1/gis/stand_grid.asc</fileName>").arg(fixtureDir));
        xml.replace(QStringLiteral("<DEM>gis/dem.asc</DEM>"),
                    QStringLiteral("<DEM>%1/gis/dem.asc</DEM>").arg(fixtureDir));

        const QString newInit = QStringLiteral(
            "<initialization>\n"
            "  <mode>standgrid</mode>\n"
            "  <type>distribution</type>\n"
            "  <file>stand_trees.csv</file>\n"
            "  <saplingFile>stand_saplings.csv</saplingFile>\n"
            "  <randomFunction>1-x^2</randomFunction>\n"
            "  <stockingCap>1.2</stockingCap>\n"
            "  <heightGrid>\n"
            "    <enabled>true</enabled>\n"
            "    <legacyMode>%1</legacyMode>\n"
            "    <fileName>height_grid.asc</fileName>\n"
            "    <fitFormula>polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)</fitFormula>\n"
            "  </heightGrid>\n"
            "  <speciesGrid>\n"
            "    <enabled>%2</enabled>\n"
            "    <fileName>species_grid.asc</fileName>\n"
            "    <mappingFileName>species_mapping.csv</mappingFileName>\n"
            "    <canopyWeightFormula>polygon(x, 0.3,0, 0.7,1)</canopyWeightFormula>\n"
            "    <normalizeOrphanClasses>true</normalizeOrphanClasses>\n"
            "  </speciesGrid>\n"
            "  <saplings>\n"
            "    <lightFormula>polygon(x, 0,0.05, 0.1,0.7, 0.4,1)</lightFormula>\n"
            "    <seedSourceWeight>0.45</seedSourceWeight>\n"
            "    <maxRepresentedStems>10000</maxRepresentedStems>\n"
            "  </saplings>\n"
            "  <snags>\n"
            "    <swdC>1500</swdC><swdCN>334</swdCN><swdCount>15</swdCount>\n"
            "    <otherC>400</otherC><otherCN>22.95</otherCN>\n"
            "    <swdDecompRate>0.036</swdDecompRate><swdHalfLife>32</swdHalfLife>\n"
            "    <otherAbovegroundFraction>0.2</otherAbovegroundFraction><woodDecompRate></woodDecompRate>\n"
            "  </snags>\n"
            "</initialization>"
        ).arg(legacyHeightMode ? QStringLiteral("true") : QStringLiteral("false"),
              legacyHeightMode ? QStringLiteral("false") : QStringLiteral("true"));
        int iStart = xml.indexOf(QStringLiteral("<initialization>"));
        int iEnd = xml.indexOf(QStringLiteral("</initialization>")) + QStringLiteral("</initialization>").length();
        if (iStart <= 0 || iEnd <= iStart)
            return QString();
        xml.replace(iStart, iEnd - iStart, newInit);

        const QString outPath = tmpDir.filePath(name);
        writeText(outPath, xml);
        return outPath;
    };

    const QString xmlSingle = makeProjectXml(QStringLiteral("proj_1t.xml"), false, 1, QStringLiteral("out_1t.sqlite"));
    const QString xmlMulti = makeProjectXml(QStringLiteral("proj_4t.xml"), true, 4, QStringLiteral("out_4t.sqlite"));
    QVERIFY(!xmlSingle.isEmpty());
    QVERIFY(!xmlMulti.isEmpty());

    auto runAndCollect = [&](const QString &xmlPath,
                             std::vector<TreeRecord> &outTrees,
                             std::vector<SapRecord> &outSaps,
                             bool checkEcology) {
        GlobalSettings::instance()->resetScriptEngine();
        ModelController mc;
        QVERIFY(mc.setFileName(xmlPath));
        mc.create();
        QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
        QVERIFY(mc.model() != nullptr);

        Model *m = mc.model();
        outTrees.clear();
        outSaps.clear();

        int stand1PiabOnSpruce = 0;
        int stand1PiabTotal = 0;
        int stand1UnderFasyOnSpruce = 0;
        int stand1UnderFasyTotal = 0;
        int stand2PiabOnOak = 0;
        int stand2PiabOnSpruce = 0;
        int stand3PiabOn22m = 0;
        int stand3PiabOnGap = 0;

        auto collectSaplings = [&](std::vector<SapRecord> &dst) {
            dst.clear();
            for (const ResourceUnit *ru : m->ruList()) {
                SaplingCell *cells = ru->saplingCellArray();
                for (int c = 0; c < cPxPerHectare; ++c) {
                    if (cells[c].state() == SaplingCell::ECellState::CellInvalid)
                        continue;
                    for (int s = 0; s < SaplingCell::NSapCells; ++s) {
                        if (cells[c].saplings[s].is_occupied()) {
                            const SaplingTree &st = cells[c].saplings[s];
                            dst.push_back(SapRecord{ru->index(), c, st.species_index, st.height, st.age});
                        }
                    }
                }
            }
            std::sort(dst.begin(), dst.end());
        };

        auto clearSaplings = [&]() {
            for (const ResourceUnit *ru : m->ruList()) {
                SaplingCell *cells = ru->saplingCellArray();
                for (int c = 0; c < cPxPerHectare; ++c) {
                    if (cells[c].state() == SaplingCell::ECellState::CellInvalid)
                        continue;
                    for (int s = 0; s < SaplingCell::NSapCells; ++s)
                        cells[c].saplings[s].clear();
                    cells[c].setState(SaplingCell::ECellState::CellEmpty);
                }
            }
        };

        for (const ResourceUnit *ru : m->ruList()) {
            for (const Tree &t : ru->constTrees()) {
                QPoint p2 = t.positionIndex();
                outTrees.push_back(TreeRecord{ru->index(), p2.x(), p2.y(), t.species()->id(), t.dbh(), t.height()});

                if (checkEcology) {
                    QPoint p10 = p2 / cPxPerHeight;
                    int sid = m->standGrid()->grid().constValueAtIndex(p10);
                    // Grid coordinate inside [0..39] x [0..19]:
                    int gx = static_cast<int>(t.position().x() / 10.0);
                    int gy = static_cast<int>(t.position().y() / 10.0);

                    if (sid == 1 && t.species()->id() == QLatin1String("piab") && t.height() > 20.0f) {
                        ++stand1PiabTotal;
                        if (gy >= 3 && gx < 8) ++stand1PiabOnSpruce;
                    }
                    if (sid == 1 && t.species()->id() == QLatin1String("fasy") && t.height() < 14.0f) {
                        ++stand1UnderFasyTotal;
                        if (gy >= 3 && gx < 8) ++stand1UnderFasyOnSpruce;
                    }
                    if (sid == 2 && t.species()->id() == QLatin1String("piab")) {
                        if (gx % 2 == 0) ++stand2PiabOnSpruce;
                        else ++stand2PiabOnOak;
                    }
                    if (sid == 3 && t.species()->id() == QLatin1String("piab")) {
                        if (gy % 3 == 0) ++stand3PiabOnGap;
                        else ++stand3PiabOn22m;
                    }
                }
            }
        }
        collectSaplings(outSaps);

        if (checkEcology) {
            // Stand 1 canopy piab strongly selects spruce RS pixels
            QVERIFY(stand1PiabTotal > 20);
            QVERIFY2(stand1PiabOnSpruce > 0.75 * stand1PiabTotal,
                     qPrintable(QString("piab on spruce: %1/%2").arg(stand1PiabOnSpruce).arg(stand1PiabTotal)));

            // Stand 1 understory fasy enters spruce canopy freely due to canopy attenuation
            QVERIFY(stand1UnderFasyTotal > 20);
            QVERIFY2(stand1UnderFasyOnSpruce > 0.25 * stand1UnderFasyTotal,
                     qPrintable(QString("understory fasy on spruce: %1/%2").arg(stand1UnderFasyOnSpruce).arg(stand1UnderFasyTotal)));

            // Stand 2 pure piab orphan normalization avoids leaving oak pixels empty
            QVERIFY(stand2PiabOnSpruce > 10 && stand2PiabOnOak > 10);
            double ratio = static_cast<double>(stand2PiabOnOak) / static_cast<double>(stand2PiabOnSpruce);
            QVERIFY2(ratio > 0.5 && ratio < 2.0, qPrintable(QString("stand 2 oak/spruce ratio: %1").arg(ratio)));

            // Stand 3 tall trees (35m) fall back via height tail onto 22m pixels, avoiding 0m gaps
            QVERIFY(stand3PiabOn22m > 10);
            QVERIFY2(stand3PiabOnGap == 0 || stand3PiabOnGap < 0.05 * stand3PiabOn22m,
                     qPrintable(QString("stand 3 gap landings: %1 / %2").arg(stand3PiabOnGap).arg(stand3PiabOn22m)));

            // Stand 1 saplings: light-demanding bepe should have higher mean LIF than shade-tolerant fasy
            double sumLifBepe = 0.0, sumLifFasy = 0.0;
            int cntBepe = 0, cntFasy = 0;
            int stand2SmallFasyCohorts = 0;
            const int fasyIdx = m->speciesSet()->species(QStringLiteral("fasy"))->index();
            const int bepeIdx = m->speciesSet()->species(QStringLiteral("bepe"))->index();

            for (const ResourceUnit *ru : m->ruList()) {
                SaplingCell *cells = ru->saplingCellArray();
                QPoint offset = ru->cornerPointOffset();
                for (int c = 0; c < cPxPerHectare; ++c) {
                    if (cells[c].state() == SaplingCell::ECellState::CellInvalid)
                        continue;
                    QPoint pos2m = offset + QPoint(c % cPxPerRU, c / cPxPerRU);
                    int sid = m->standGrid()->standIDFromLIFCoord(pos2m);
                    float lif = m->grid()->constValueAtIndex(pos2m);
                    for (int s = 0; s < SaplingCell::NSapCells; ++s) {
                        if (!cells[c].saplings[s].is_occupied())
                            continue;
                        int sp = cells[c].saplings[s].species_index;
                        if (sid == 1 && sp == bepeIdx) { sumLifBepe += lif; ++cntBepe; }
                        if (sid == 1 && sp == fasyIdx) { sumLifFasy += lif; ++cntFasy; }
                        if (sid == 2 && sp == fasyIdx) { ++stand2SmallFasyCohorts; }
                    }
                }
            }
            QVERIFY(cntBepe > 50 && cntFasy > 50);
            double meanLifBepe = sumLifBepe / cntBepe;
            double meanLifFasy = sumLifFasy / cntFasy;
            QVERIFY2(meanLifBepe > meanLifFasy + 0.03,
                     qPrintable(QString("mean LIF bepe=%1 fasy=%2").arg(meanLifBepe).arg(meanLifFasy)));

            // Stand 2 small 0.25m seedlings (8000/ha) with maxRepresentedStems=10000 cap should create many cohorts (~80% cover)
            QVERIFY2(stand2SmallFasyCohorts > 300,
                     qPrintable(QString("stand 2 small fasy cohorts: %1").arg(stand2SmallFasyCohorts)));

            // Direct 1-thread vs 4-thread determinism check for StandLoader::processAfterInit() on fixed LIF grid
            auto runDirectSaplings = [&](bool multithreaded, std::vector<SapRecord> &dst) {
                clearSaplings();
                QThreadPool::globalInstance()->setMaxThreadCount(multithreaded ? 4 : 1);
                const_cast<ThreadRunner&>(m->threadExec()).setMultithreading(multithreaded);
                RandomGenerator::setup(RandomGenerator::ergMersenneTwister, 7777);

                StandLoader directLoader(m);
                auto hg = std::make_unique<InitHeightGrid>();
                QVERIFY(hg->loadFromFile(tmpDir.filePath(QStringLiteral("height_grid.asc"))));
                directLoader.setInitHeightGrid(std::move(hg), QStringLiteral("polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)"));
                auto sg = std::make_unique<InitSpeciesGrid>();
                sg->loadMapping(tmpDir.filePath(QStringLiteral("species_mapping.csv")), m->speciesSet());
                QVERIFY(sg->loadRaster(tmpDir.filePath(QStringLiteral("species_grid.asc"))));
                directLoader.setInitSpeciesGrid(std::move(sg), QStringLiteral("polygon(x, 0.3,0, 0.7,1)"), true);
                directLoader.processAfterInit();

                collectSaplings(dst);
            };

            std::vector<SapRecord> sapsDirect1, sapsDirect4;
            runDirectSaplings(false, sapsDirect1);
            runDirectSaplings(true, sapsDirect4);
            const_cast<ThreadRunner&>(m->threadExec()).setMultithreading(false);
            QThreadPool::globalInstance()->setMaxThreadCount(QThread::idealThreadCount());
            QVERIFY(sapsDirect1.size() > 1000);
            QCOMPARE(sapsDirect1.size(), sapsDirect4.size());
            QVERIFY(sapsDirect1 == sapsDirect4);

            // Height-column validation in loadSaplingsLIF / computeStandSaplings:
            // requires either 'height' alone or both 'height_from' and 'height_to'
            StandLoader valLoader(m);
            const QStringList invalidHeightCsvs = {
                QStringLiteral("species;count\npiab;100\n"),
                QStringLiteral("species;count;height_from\npiab;100;0.5\n"),
                QStringLiteral("species;count;height_to\npiab;100;1.5\n"),
                QStringLiteral("species;count;height;height_from;height_to\npiab;100;1.0;0.5;1.5\n")
            };
            for (const QString &csvStr : invalidHeightCsvs) {
                CSVFile csv;
                QVERIFY(csv.loadFromString(csvStr));
                QVERIFY_THROWS_EXCEPTION(IException, valLoader.loadSaplingsLIF(1, csv, 0, 0));
            }
            {
                clearSaplings();
                CSVFile csvOk;
                QVERIFY(csvOk.loadFromString(QStringLiteral("species;count;height;age\npiab;100;1.2;5\n")));
                QVERIFY(valLoader.loadSaplingsLIF(1, csvOk, 0, 0) > 0);
            }

            // Legacy / non-RS sapling path also honors maxRepresentedStems (10000 default vs 0 uncapped)
            {
                StandLoader legacySapLoader(m);
                CSVFile csvSmall;
                QVERIFY(csvSmall.loadFromString(QStringLiteral("species;count;height_from;height_to;age;age4m\nfasy;8000;0.20;0.35;0;12\n")));

                std::vector<SapRecord> sapsCapped, sapsUncapped;
                clearSaplings();
                legacySapLoader.setSaplingOptions(QString(), 1.0, 10000.0);
                QVERIFY(legacySapLoader.loadSaplingsLIF(2, csvSmall, 0, 0) > 0);
                collectSaplings(sapsCapped);

                clearSaplings();
                legacySapLoader.setSaplingOptions(QString(), 1.0, 0.0);
                QVERIFY(legacySapLoader.loadSaplingsLIF(2, csvSmall, 0, 0) > 0);
                collectSaplings(sapsUncapped);

                QVERIFY2(sapsCapped.size() > 300,
                         qPrintable(QString("legacy capped cohorts=%1").arg(sapsCapped.size())));
                QVERIFY2(!sapsUncapped.empty() && sapsUncapped.size() < sapsCapped.size() / 2,
                         qPrintable(QString("legacy uncapped=%1 vs capped=%2").arg(sapsUncapped.size()).arg(sapsCapped.size())));
            }
        }

        std::sort(outTrees.begin(), outTrees.end());
        mc.destroy();
    };

    std::vector<TreeRecord> trees1, trees4;
    std::vector<SapRecord> saps1, saps4;

    runAndCollect(xmlSingle, trees1, saps1, true);
    runAndCollect(xmlMulti, trees4, saps4, false);

    QCOMPARE(trees1.size(), trees4.size());
    QVERIFY(trees1 == trees4);
    QVERIFY(saps1.size() > 1000);
    QVERIFY(saps4.size() > 1000);

    // Verify heightGrid.legacyMode=true uses legacy rejection sampling respecting heightGrid constraints
    const QString xmlLegacyH = makeProjectXml(QStringLiteral("proj_legacy_h.xml"), false, 1, QStringLiteral("out_legacy_h.sqlite"), true);
    QVERIFY(!xmlLegacyH.isEmpty());
    {
        GlobalSettings::instance()->resetScriptEngine();
        ModelController mc;
        QVERIFY(mc.setFileName(xmlLegacyH));
        mc.create();
        QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
        QVERIFY(mc.model() != nullptr);

        int totalLegacyTrees = 0;
        int stand1TallTotal = 0;
        int stand1TallCanopy = 0;
        for (const ResourceUnit *ru : mc.model()->ruList()) {
            for (const Tree &t : ru->constTrees()) {
                ++totalLegacyTrees;
                QPoint p10 = t.positionIndex() / cPxPerHeight;
                int sid = mc.model()->standGrid()->grid().constValueAtIndex(p10);
                int gy = static_cast<int>(t.position().y() / 10.0);
                if (sid == 1 && t.height() > 20.0f) {
                    ++stand1TallTotal;
                    if (gy >= 3)
                        ++stand1TallCanopy;
                }
            }
        }
        QCOMPARE(totalLegacyTrees, static_cast<int>(trees1.size()));
        QVERIFY(stand1TallTotal > 100);
        const double fracCanopy = static_cast<double>(stand1TallCanopy) / stand1TallTotal;
        QVERIFY2(fracCanopy > 0.95, qPrintable(QString("legacyMode heightGrid Stand1 tall canopy frac=%1").arg(fracCanopy)));
        mc.destroy();
    }
}
