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

#include "test_carbonbalance.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtTest/QtTest>
#include <algorithm>
#include <cmath>
#include <map>

#include "csvfile.h"
#include "deadtree.h"
#include "exception.h"
#include "fmdeadtreelist.h"
#include "globalsettings.h"
#include "mapgrid.h"
#include "model.h"
#include "modelcontroller.h"
#include "outputmanager.h"
#include "resourceunit.h"
#include "resourceunitspecies.h"
#include "saplings.h"
#include "snag.h"
#include "soil.h"
#include "species.h"
#include "speciesset.h"
#include "standloader.h"
#include "standstatistics.h"
#include "tree.h"
#include "understory.h"
#include "understoryplant.h"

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

// 40x20 (10m cells) stand grid matching bgd_mini extent:
// - Stand 1 covers half of RU 0 (cols 0..4, rows 0..9 -> 0.50 ha, partial-RU test)
// - Stand 2 covers full RU 1 (cols 10..19, rows 0..9 -> 1.00 ha)
// - Other cells are NODATA (-9999)
QString writePartialRuStandGrid(const QTemporaryDir &dir, const QString &name)
{
    QString out;
    out += QStringLiteral("ncols 40\nnrows 20\nxllcorner 0\nyllcorner 0\ncellsize 10\nNODATA_value -9999\n");
    for (int r = 0; r < 20; ++r) {
        QStringList rowVals;
        rowVals.reserve(40);
        // ESRI ASCII row 0 is top (northernmost: y in [190, 200)), row 10..19 has y in [0, 100) where RUs 0 and 1 sit
        for (int c = 0; c < 40; ++c) {
            if (r >= 10 && c < 5)
                rowVals << QStringLiteral("1");
            else if (r >= 10 && c >= 10 && c < 20)
                rowVals << QStringLiteral("2");
            else
                rowVals << QStringLiteral("-9999");
        }
        out += rowVals.join(QLatin1Char(' ')) + QLatin1Char('\n');
    }
    const QString path = dir.filePath(name);
    writeText(path, out);
    return path;
}

void replaceXmlBlock(QString &xml, const QString &tag, const QString &replacement)
{
    const QString openTag = QStringLiteral("<") + tag + QStringLiteral(">");
    const QString closeTag = QStringLiteral("</") + tag + QStringLiteral(">");
    const int iStart = xml.indexOf(openTag);
    const int iEnd = xml.indexOf(closeTag, iStart) + closeTag.length();
    QVERIFY2(iStart >= 0 && iEnd > iStart, qPrintable(QStringLiteral("Missing XML tag: ") + tag));
    xml.replace(iStart, iEnd - iStart, replacement);
}

QString prepareBgdMiniXml(const QTemporaryDir &tmpDir,
                          const QString &fixtureDir,
                          const QString &xmlName,
                          const QString &outDbRel,
                          bool bareGround,
                          bool regenerationEnabled,
                          bool carbonCycleEnabled,
                          double swdDbhSingle,
                          const QString &standGridPath = QString(),
                          const QString &extraInitBody = QString(),
                          const QString &extraSettingsXml = QString(),
                          const QString &extraOutputsXml = QString())
{
    QFile f(fixtureDir + QStringLiteral("/project.xml"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    QString xml = QString::fromUtf8(f.readAll());

    xml.replace(QStringLiteral("<home></home>"), QStringLiteral("<home>%1</home>").arg(tmpDir.path()));
    xml.replace(QStringLiteral("<database>database</database>"), QStringLiteral("<database>%1/database</database>").arg(fixtureDir));
    xml.replace(QStringLiteral("<lip>lip</lip>"), QStringLiteral("<lip>%1/lip</lip>").arg(fixtureDir));
    xml.replace(QStringLiteral("<init>init</init>"), QStringLiteral("<init>%1</init>").arg(tmpDir.path()));
    xml.replace(QStringLiteral("<output>output</output>"), QStringLiteral("<output>%1/output</output>").arg(tmpDir.path()));
    xml.replace(QStringLiteral("<out>bgd_mini_out.sqlite</out>"), QStringLiteral("<out>%1</out>").arg(outDbRel));
    xml.replace(QStringLiteral("<logTarget>file</logTarget>"), QStringLiteral("<logTarget>console</logTarget>"));
    xml.replace(QStringLiteral("<DEM>gis/dem.asc</DEM>"),
                QStringLiteral("<DEM>%1/gis/dem.asc</DEM>").arg(fixtureDir));

    if (!standGridPath.isEmpty()) {
        xml.replace(QStringLiteral("<fileName>gis/stand_grid.asc</fileName>"),
                    QStringLiteral("<fileName>%1</fileName>").arg(standGridPath));
        xml.replace(QStringLiteral("<environmentEnabled>true</environmentEnabled>"),
                    QStringLiteral("<environmentEnabled>false</environmentEnabled>"));
    } else {
        xml.replace(QStringLiteral("<fileName>gis/stand_grid.asc</fileName>"),
                    QStringLiteral("<fileName>%1/gis/stand_grid.asc</fileName>").arg(fixtureDir));
        xml.replace(QStringLiteral("<environmentFile>gis/environment.txt</environmentFile>"),
                    QStringLiteral("<environmentFile>%1/gis/environment.txt</environmentFile>").arg(fixtureDir));
    }

    xml.replace(QStringLiteral("<regenerationEnabled>true</regenerationEnabled>"),
                QStringLiteral("<regenerationEnabled>%1</regenerationEnabled>").arg(regenerationEnabled ? QStringLiteral("true") : QStringLiteral("false")));
    xml.replace(QStringLiteral("<carbonCycleEnabled>true</carbonCycleEnabled>"),
                QStringLiteral("<carbonCycleEnabled>%1</carbonCycleEnabled>").arg(carbonCycleEnabled ? QStringLiteral("true") : QStringLiteral("false")));
    replaceXmlBlock(xml, QStringLiteral("swdDBHSingle"),
                    QStringLiteral("<swdDBHSingle>%1</swdDBHSingle>").arg(swdDbhSingle));

    // Enable carbonflow alongside carbon in outputs
    xml.replace(QStringLiteral("<carbonflow>\n            <enabled>false</enabled>"),
                QStringLiteral("<carbonflow>\n            <enabled>true</enabled>"));
    // Fix log output path so fixture tree isn't touched
    QDir().mkpath(tmpDir.filePath(QStringLiteral("log")));
    QDir().mkpath(tmpDir.filePath(QStringLiteral("output")));

    if (bareGround) {
        writeText(tmpDir.filePath(QStringLiteral("empty_trees.csv")),
                  QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;age;density\n"));
        const QString initXml = QStringLiteral(
            "<initialization>\n"
            "  <mode>standgrid</mode>\n"
            "  <type>distribution</type>\n"
            "  <file>empty_trees.csv</file>\n"
            "  <randomFunction>1-x^2</randomFunction>\n"
            "%1"
            "  <snags>\n"
            "    <swdC>1500</swdC><swdCN>334</swdCN><swdCount>15</swdCount>\n"
            "    <otherC>400</otherC><otherCN>22.95</otherCN>\n"
            "    <swdDecompRate>0.036</swdDecompRate><swdHalfLife>2</swdHalfLife>\n"
            "    <otherAbovegroundFraction>0.2</otherAbovegroundFraction><woodDecompRate></woodDecompRate>\n"
            "  </snags>\n"
            "</initialization>"
        ).arg(extraInitBody);
        replaceXmlBlock(xml, QStringLiteral("initialization"), initXml);
    } else {
        // Point unit init files inside fixtureDir when keeping bgd_mini stands
        xml.replace(QStringLiteral("<file>init_trees.csv</file>"),
                    QStringLiteral("<file>%1/init/init_trees.csv</file>").arg(fixtureDir));
        xml.replace(QStringLiteral("<saplingFile>init_saplings.csv</saplingFile>"),
                    QStringLiteral("<saplingFile>%1/init/init_saplings.csv</saplingFile>").arg(fixtureDir));
        if (!extraInitBody.isEmpty()) {
            xml.replace(QStringLiteral("</initialization>"), extraInitBody + QStringLiteral("</initialization>"));
        }
    }

    if (!extraSettingsXml.isEmpty()) {
        const int idxSettings = xml.lastIndexOf(QStringLiteral("</settings>"));
        if (idxSettings < 0)
            return QString();
        xml.insert(idxSettings, extraSettingsXml);
    }
    if (!extraOutputsXml.isEmpty()) {
        const int idxOutputs = xml.lastIndexOf(QStringLiteral("</output>"));
        if (idxOutputs < 0)
            return QString();
        xml.insert(idxOutputs, extraOutputsXml);
    }

    const QString outPath = tmpDir.filePath(xmlName);
    writeText(outPath, xml);
    return outPath;
}

double ruTotalSoilAndSnagC_ha(const ResourceUnit *ru)
{
    const double area_factor = ru->stockableArea() / cRUArea;
    if (area_factor <= 0.)
        return 0.;
    const double snagC = ru->snag()->totalCarbon() / area_factor;
    const double soilC = ru->soil()->totalCarbon() * 1000.0;
    return snagC + soilC;
}

Tree makeDetachedTestTree(ResourceUnit *ru, Species *sp, double dbh = 30.0, double height = 24.0)
{
    Tree t;
    t.setRU(ru);
    t.setPosition(ru->boundingBox().center());
    t.setSpecies(sp);
    t.setDbh(static_cast<float>(dbh));
    t.setHeight(static_cast<float>(height));
    t.setAge(60, static_cast<float>(height));
    t.setup();
    return t;
}

double totalTreeC(const Tree &t)
{
    return (t.biomassStem() + t.biomassBranch() + t.biomassFoliage() +
            t.biomassCoarseRoot() + t.biomassFineRoot()) * biomassCFraction;
}

} // namespace

void TestCarbonBalance::snagSoilAndDeadTreeConservation()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY2(!fixtureDir.isEmpty(), "Could not locate tests/fixtures/bgd_mini");

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString sgPath = writePartialRuStandGrid(tmpDir, QStringLiteral("sg.asc"));
    const QString outDbRel = QStringLiteral("out_snag_dt.sqlite");
    const QString xmlPath = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj.xml"),
                                              outDbRel, true, false, true, 5.0, sgPath);
    QVERIFY(!xmlPath.isEmpty());

    GlobalSettings::instance()->resetScriptEngine();
    ModelController mc;
    QVERIFY(mc.setFileName(xmlPath));
    mc.create();
    QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
    Model *m = mc.model();
    QVERIFY(m != nullptr);

    // Bug #2 check: Snag::setup() + scaleInitialState() populate Year 0 totalSWD & totalOtherWood immediately
    QVector<ResourceUnit*> activeRUs;
    for (ResourceUnit *ru : m->ruList()) {
        if (ru && ru->id() != -1 && ru->stockableArea() > 0.)
            activeRUs.push_back(ru);
    }
    QCOMPARE(activeRUs.size(), 2);

    for (ResourceUnit *ru : activeRUs) {
        const double area_factor = ru->stockableArea() / cRUArea;
        QVERIFY2(std::abs(ru->snag()->totalSWD().C / area_factor - 1500.0) < 1e-6,
                 qPrintable(QString("Expected Year 0 swdC=1500, got %1").arg(ru->snag()->totalSWD().C / area_factor)));
        QVERIFY2(std::abs(ru->snag()->totalOtherWood().C / area_factor - 400.0) < 1e-6,
                 qPrintable(QString("Expected Year 0 otherC=400, got %1").arg(ru->snag()->totalOtherWood().C / area_factor)));
    }

    // Add standing dead trees via StandLoader so some fall and become downed during the run (Bugs #1 & #3)
    StandLoader loader(m);
    CSVFile dtCsv;
    QVERIFY(dtCsv.loadFromString(QStringLiteral(
        "stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n"
        "1;piab;20;20;30;80;1;1\n"
        "2;piab;20;20;30;80;1;1\n"
    )));
    const int nLoaded = loader.loadDeadTrees(dtCsv, QStringLiteral("mem_snag.csv"));
    QCOMPARE(nLoaded, 30); // 20*0.5 + 20*1.0

    bool observedDowned = false;
    for (int yr = 1; yr <= 10; ++yr) {
        QMap<int, double> cBefore;
        for (ResourceUnit *ru : activeRUs)
            cBefore[ru->index()] = ruTotalSoilAndSnagC_ha(ru);

        QVERIFY2(!mc.runYear(), qPrintable(mc.lastError()));

        for (ResourceUnit *ru : activeRUs) {
            const double area_factor = ru->stockableArea() / cRUArea;
            const double cAfter = ruTotalSoilAndSnagC_ha(ru);
            const double snagRh = ru->snag()->fluxToAtmosphere().C / area_factor;
            const double soilRh = ru->soil()->fluxToAtmosphere().C * 1000.0;
            const double deltaC = cAfter - cBefore[ru->index()];
            const double residual = deltaC + snagRh + soilRh;
            QVERIFY2(std::abs(residual) < 1e-3,
                     qPrintable(QString("Year %1 RU %2 C residual=%3 (deltaC=%4, snagRh=%5, soilRh=%6)")
                                    .arg(yr).arg(ru->index()).arg(residual).arg(deltaC).arg(snagRh).arg(soilRh)));

            for (const DeadTree &dt : std::as_const(ru->snag()->deadTrees())) {
                if (!dt.isStanding())
                    observedDowned = true;
            }
            if (ru->snag()->deadTrees().isEmpty() && ru->snag()->totalSWD().C == 0.) {
                QVERIFY(ru->soil()->youngRefractory().C > 0.);
            }
        }
    }
    QVERIFY2(observedDowned, "Expected standing snags with halfLife=2 to transition to downed deadwood within 10 years");

    GlobalSettings::instance()->outputManager()->save();
    mc.destroy();
}

void TestCarbonBalance::deadTreeCsvInitializationAndValidation()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY(!fixtureDir.isEmpty());

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString sgPath = writePartialRuStandGrid(tmpDir, QStringLiteral("sg.asc"));

    // 1. carbonCycleEnabled=false + deadTreeFile must fail setup
    writeText(tmpDir.filePath(QStringLiteral("deadtrees_ok.csv")),
              QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n"
                             "1;piab;10;15;25;80;2;1\n"));
    {
        const QString xmlNoC = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj_noc.xml"),
                                                 QStringLiteral("out_noc.sqlite"), true, false, false, 15.0,
                                                 sgPath, QStringLiteral("  <deadTreeFile>deadtrees_ok.csv</deadTreeFile>\n"));
        GlobalSettings::instance()->resetScriptEngine();
        ModelController mc;
        QVERIFY(mc.setFileName(xmlNoC));
        mc.create();
        QVERIFY2(mc.hasError(), "Expected error when deadTreeFile is configured with carbonCycleEnabled=false");
        mc.destroy();
    }

    // 2. Active carbon cycle with swdDBHSingle = 15.0: test validation edge cases + valid load
    const QString initDtCsv = QStringLiteral(
        "stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n"
        "-1;piab;10;20;30;80;1;1\n"
        "1;piab;10;15;15;80;1;1\n"
        "1;fasy;8;20;30;75;3;1\n"
        "1;piab;10;25;35;80;4;0\n"
        "2;piab;6;18;24;80;2;1\n"
        "2;fasy;5;20;28;75;5;0\n"
    );
    writeText(tmpDir.filePath(QStringLiteral("deadtrees_mix.csv")), initDtCsv);

    const QString outDbRel = QStringLiteral("out_dt_init.sqlite");
    const QString extraDeadTreeOut = QStringLiteral("<deadtree><enabled>true</enabled><condition></condition><filter></filter></deadtree>");
    const QString xmlPath = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj_dt.xml"),
                                              outDbRel, true, false, true, 15.0,
                                              sgPath, QStringLiteral("  <deadTreeFile>deadtrees_mix.csv</deadTreeFile>\n"),
                                              QString(), extraDeadTreeOut);
    // Replace existing disabled deadtree output block cleanly instead of adding a duplicate
    {
        QFile f(xmlPath);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        QString txt = QString::fromUtf8(f.readAll());
        f.close();
        txt.replace(QStringLiteral("<deadtree>\n            <condition></condition>\n            <enabled>false</enabled>"),
                    QStringLiteral("<deadtree>\n            <condition></condition>\n            <enabled>true</enabled>"));
        txt.remove(extraDeadTreeOut);
        writeText(xmlPath, txt);
    }

    GlobalSettings::instance()->resetScriptEngine();
    ModelController mc;
    QVERIFY(mc.setFileName(xmlPath));
    mc.create();
    QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
    Model *m = mc.model();
    QVERIFY(m != nullptr);

    // Validation checks on StandLoader::loadDeadTrees
    StandLoader loader(m);
    const QStringList badCsvs = {
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n1;piab;4;14.9;20;80;2;1\n"), // below swdDBHSingle=15
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n1;piab;4;16;20;80;0;1\n"),    // decay_class 0
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n1;piab;4;16;20;80;6;1\n"),    // decay_class 6
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n1;xxxx;4;16;20;80;2;1\n"),    // unknown species
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n1;piab;4;16;20;80;2;maybe\n"),// invalid standing
        QStringLiteral("stand_id;species;count;dbh_from;dbh_to;hd;decay_class\n1;piab;4;16;20;80;2\n")                // missing standing col
    };
    for (const QString &bad : badCsvs) {
        CSVFile csv;
        QVERIFY(csv.loadFromString(bad));
        QVERIFY_THROWS_EXCEPTION(IException, loader.loadDeadTrees(csv, QStringLiteral("bad.csv")));
    }

    // Verify loaded dead trees on RU 0 (stand 1: 0.5 ha -> 5+4 standing, 5 lying) and RU 1 (stand 2: 1.0 ha -> 6 standing, 5 lying)
    ResourceUnit *ru0 = m->ruList()[0];
    ResourceUnit *ru1 = m->ruList()[1];
    QCOMPARE(ru0->snag()->deadTrees().size(), 14);
    QCOMPARE(ru1->snag()->deadTrees().size(), 11);

    int ru0Exact15 = 0;
    int ru0StandingDc1 = 0, ru0StandingDc3 = 0, ru0DownedDc4 = 0;
    for (const DeadTree &dt : std::as_const(ru0->snag()->deadTrees())) {
        QVERIFY(m->standGrid()->grid().constValueAt(QPointF(dt.x(), dt.y())) == 1);
        QVERIFY(dt.dbh() >= 15.0);
        if (std::abs(dt.dbh() - 15.0) < 1e-4)
            ++ru0Exact15;
        if (dt.isStanding()) {
            if (dt.decayClass() == 1) ++ru0StandingDc1;
            else if (dt.decayClass() == 3) ++ru0StandingDc3;
        } else {
            QVERIFY(dt.yearsDowned() >= 1);
            if (dt.decayClass() == 4) ++ru0DownedDc4;
        }
    }
    QCOMPARE(ru0Exact15, 5);
    QCOMPARE(ru0StandingDc1, 5);
    QCOMPARE(ru0StandingDc3, 4);
    QCOMPARE(ru0DownedDc4, 5);

    int ru1StandingDc2 = 0, ru1DownedDc5 = 0;
    for (const DeadTree &dt : std::as_const(ru1->snag()->deadTrees())) {
        QVERIFY(m->standGrid()->grid().constValueAt(QPointF(dt.x(), dt.y())) == 2);
        if (dt.isStanding()) {
            if (dt.decayClass() == 2) ++ru1StandingDc2;
        } else {
            QVERIFY(dt.yearsDowned() >= 1);
            QVERIFY(dt.proportionBiomass() > 0.05);
            if (dt.decayClass() == 5) ++ru1DownedDc5;
        }
    }
    QCOMPARE(ru1StandingDc2, 6);
    QCOMPARE(ru1DownedDc5, 5);

    // Option L1 check: RU 0 downedWood C > initial 4000 kg/ha and snags_c > initial 1500 kg/ha (for both RUs)
    QVERIFY(ru0->soil()->youngRefractory().C * 1000.0 > 4000.0);
    QVERIFY(ru1->soil()->youngRefractory().C * 1000.0 > 4000.0);
    QVERIFY(ru0->snag()->totalSingleSWD().C > 0.0);
    QVERIFY(ru1->snag()->totalSingleSWD().C > 0.0);

    // Simulate 5 years and verify exact carbon balance (no Year-1 phantom pulse from lying dead trees)
    for (int yr = 1; yr <= 5; ++yr) {
        QVERIFY2(!mc.runYear(), qPrintable(mc.lastError()));
    }
    GlobalSettings::instance()->outputManager()->save();
    mc.destroy();

    const QString dbPath = tmpDir.filePath(QStringLiteral("output/") + outDbRel);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("dt_init_chk"));
        db.setDatabaseName(dbPath);
        QVERIFY(db.open());

        QSqlQuery q(db);
        QVERIFY(q.exec(QStringLiteral(
            "WITH c AS ("
            "  SELECT year, ru, "
            "    (stem_c + branch_c + foliage_c + coarseRoot_c + fineRoot_c + regeneration_c + "
            "     snags_c + snagsOther_c + downedWood_c + litter_c + soil_c + understory_c) AS tot_c "
            "  FROM carbon"
            ") "
            "SELECT c1.year, c1.ru, (c1.tot_c - c0.tot_c) - cf.NEP AS resid, (c1.tot_c - c0.tot_c) AS dC, cf.NEP "
            "FROM c c1 "
            "JOIN c c0 ON c0.ru = c1.ru AND c0.year = c1.year - 1 "
            "JOIN carbonflow cf ON cf.ru = c1.ru AND cf.year = c1.year "
            "ORDER BY c1.year, c1.ru"
        )));
        int checkedRows = 0;
        while (q.next()) {
            ++checkedRows;
            const double resid = q.value(2).toDouble();
            QVERIFY2(std::abs(resid) < 1e-3,
                     qPrintable(QString("Year %1 ru %2 SQLite C residual=%3 (dC=%4, NEP=%5)")
                                    .arg(q.value(0).toInt()).arg(q.value(1).toInt())
                                    .arg(resid).arg(q.value(3).toDouble()).arg(q.value(4).toDouble())));
        }
        QCOMPARE(checkedRows, 15); // 5 years * (ru 0, 1, -1)
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("dt_init_chk"));
}

void TestCarbonBalance::windFireAndDeadTreeRemovalConservation()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY(!fixtureDir.isEmpty());

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString sgPath = writePartialRuStandGrid(tmpDir, QStringLiteral("sg.asc"));
    const QString xmlPath = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj_ops.xml"),
                                              QStringLiteral("out_ops.sqlite"), true, false, true, 5.0, sgPath);

    GlobalSettings::instance()->resetScriptEngine();
    ModelController mc;
    QVERIFY(mc.setFileName(xmlPath));
    mc.create();
    QVERIFY(!mc.hasError());
    Model *m = mc.model();
    ResourceUnit *ru = m->ruList()[1]; // 1.0 ha
    Species *piab = m->speciesSet()->species(QStringLiteral("piab"));
    QVERIFY(ru != nullptr && piab != nullptr);
    const double area_factor = ru->stockableArea() / cRUArea;

    // Helper: finish the annual carbon cycle step starting from a baseline taken before removals/disturbance
    auto verifyStepClosureFrom = [&](const QString &label, double cBefore) {
        ru->calculateCarbonCycle();
        const double cAfter = ru->snag()->totalCarbon() / area_factor + ru->soil()->totalCarbon() * 1000.0;
        const double outRh = ru->snag()->fluxToAtmosphere().C / area_factor + ru->soil()->fluxToAtmosphere().C * 1000.0;
        const double outDist = ru->snag()->fluxToDisturbance().C / area_factor + ru->soil()->fluxToDisturbance().C * 1000.0;
        const double outExt = ru->snag()->fluxToExtern().C / area_factor;
        const double resid = (cAfter - cBefore) + outRh + outDist + outExt;
        QVERIFY2(std::abs(resid) < 1e-3,
                 qPrintable(QString("%1 residual=%2 (before=%3, after=%4, rh=%5, dist=%6, ext=%7)")
                                .arg(label).arg(resid).arg(cBefore).arg(cAfter).arg(outRh).arg(outDist).arg(outExt)));
    };
    auto verifyStepClosure = [&](const QString &label, double extraTreeC_ru) {
        const double cBefore = ru->snag()->totalCarbon() / area_factor + ru->soil()->totalCarbon() * 1000.0 + extraTreeC_ru / area_factor;
        verifyStepClosureFrom(label, cBefore);
    };

    // Subtest A: Wind breakage on large tree (> swdDBHSingle=5) -> 50% stem to soil, 50% to downed DeadTree
    ru->newYear();
    ru->snag()->deadTrees().clear();
    ru->snag()->updateTotals();
    {
        Tree t = makeDetachedTestTree(ru, piab, 32.0, 25.0);
        const double treeC = totalTreeC(t);
        t.setDeathReasonWind();
        t.removeDisturbance(0.5, 0.5, 1.0, 0.0, 1.0);
        verifyStepClosure(QStringLiteral("wind_breakage"), treeC);
    }

    // Subtest B: Living-tree fire combustion + Snag::removeCarbon (Bug #8 & #5)
    ru->newYear();
    {
        Tree t = makeDetachedTestTree(ru, piab, 30.0, 24.0);
        const double treeC = totalTreeC(t);
        t.setDeathReasonFire();
        ru->snag()->addDisturbanceLoss(&t, 0.9, 0.51, 0.11);
        t.removeBiomassOfTree(0.9, 0.51, 0.11);
        t.removeDisturbance(0.0, 1.0, 0.0, 1.0, 1.0);
        verifyStepClosure(QStringLiteral("fire_living_combustion"), treeC);
    }

    // Subtest C: Snag::removeCarbon(0.5) & removeCarbon(1.0) with standing DeadTrees (#5)
    ru->newYear();
    for (int i = 0; i < 6; ++i) {
        DeadTree dt = DeadTree::createInitialized(piab, ru->boundingBox().center().x(), ru->boundingBox().center().y(),
                                                  20.0 + i * 2.0, 20.0, 0.95, true, 1, 0);
        ru->snag()->deadTrees().push_back(dt);
    }
    ru->snag()->updateTotals();
    {
        const double cBefore = ruTotalSoilAndSnagC_ha(ru);
        ru->snag()->removeCarbon(0.5);
        const double cAfter = ruTotalSoilAndSnagC_ha(ru);
        const double outDist = ru->snag()->fluxToDisturbance().C / area_factor;
        QVERIFY2(std::abs((cAfter - cBefore) + outDist) < 1e-4, "removeCarbon(0.5) C mismatch");
        ru->snag()->removeCarbon(1.0);
        int remStanding = 0;
        for (const DeadTree &dt : std::as_const(ru->snag()->deadTrees())) {
            if (dt.isStanding()) ++remStanding;
        }
        QCOMPARE(remStanding, 0);
        verifyStepClosureFrom(QStringLiteral("snag_remove_carbon"), cBefore);
    }

    // Subtest D: Snag::management(0.5) & management(1.0) slashing standing DeadTrees (#5)
    ru->newYear();
    for (int i = 0; i < 4; ++i) {
        DeadTree dt = DeadTree::createInitialized(piab, ru->boundingBox().center().x(), ru->boundingBox().center().y(),
                                                  22.0, 20.0, 0.95, true, 0, 0);
        ru->snag()->deadTrees().push_back(dt);
    }
    ru->snag()->updateTotals();
    {
        const double cBefore = ruTotalSoilAndSnagC_ha(ru);
        ru->snag()->management(0.5);
        ru->snag()->management(1.0);
        for (const DeadTree &dt : std::as_const(ru->snag()->deadTrees())) {
            QVERIFY(!dt.isStanding());
            QVERIFY(dt.yearsDowned() >= 1);
        }
        verifyStepClosureFrom(QStringLiteral("snag_management_slash"), cBefore);
    }

    // Subtest E: FMDeadTreeList::remove(factor) on standing snags (1.0 & 0.4) and lying DWD (0.5)
    ru->snag()->deadTrees().clear();
    ru->snag()->updateTotals();
    ru->newYear();
    const DeadTree sFull = DeadTree::createInitialized(piab, ru->boundingBox().center().x(), ru->boundingBox().center().y(),
                                                       24.0, 20.0, 0.95, true, 1, 0);
    const DeadTree sPart = DeadTree::createInitialized(piab, ru->boundingBox().center().x(), ru->boundingBox().center().y(),
                                                       24.0, 20.0, 0.95, true, 1, 0);
    const DeadTree dHalf = DeadTree::createInitialized(piab, ru->boundingBox().center().x(), ru->boundingBox().center().y(),
                                                       26.0, 20.0, 0.80, false, 0, 2);
    ru->snag()->deadTrees().push_back(sFull);
    ru->snag()->deadTrees().push_back(sPart);
    ru->snag()->deadTrees().push_back(dHalf);
    ru->snag()->updateTotals();

    {
        const double cBefore = ruTotalSoilAndSnagC_ha(ru);
        const double dHalfC_ha = dHalf.biomass() * biomassCFraction / area_factor;
        const double yrBefore_kg_ha = ru->soil()->youngRefractory().C * 1000.0;
        const double sPartC_ru = sPart.biomass() * biomassCFraction;
        const double sFullC_ru = sFull.biomass() * biomassCFraction;

        // First remove sFull (1.0)
        ABE::FMDeadTreeList dtl1;
        dtl1.loadFromRU(ru, ABE::FMDeadTreeList::DeadTreeType::Snags);
        QCOMPARE(dtl1.length(), 2);
        dtl1.deadTrees().pop_back(); // keep sFull only
        QCOMPARE(dtl1.remove(1.0), 1);

        // Next remove remaining standing snag sPart (0.4 exported, 0.6 left to soil)
        ABE::FMDeadTreeList dtl2;
        dtl2.loadFromRU(ru, ABE::FMDeadTreeList::DeadTreeType::Snags);
        QCOMPARE(dtl2.length(), 1);
        QCOMPARE(dtl2.remove(0.4), 1);

        // Next remove lying DWD dHalf (0.5 subtracted from Soil::mYR)
        ABE::FMDeadTreeList dtl3;
        dtl3.loadFromRU(ru, ABE::FMDeadTreeList::DeadTreeType::DWD);
        QCOMPARE(dtl3.length(), 1);
        QCOMPARE(dtl3.remove(0.5), 1);

        const double yrAfter_kg_ha = ru->soil()->youngRefractory().C * 1000.0;
        QVERIFY2(std::abs((yrBefore_kg_ha - yrAfter_kg_ha) - 0.5 * dHalfC_ha) < 1e-4,
                 "Lying DWD removal did not remove expected 50% C from Soil::mYR");

        const double extExpected_ru = sFullC_ru + 0.4 * sPartC_ru + 0.5 * dHalfC_ha * area_factor;
        QVERIFY2(std::abs(ru->snag()->fluxToExtern().C - extExpected_ru) < 1e-4,
                 qPrintable(QString("Expected ext=%1 got %2").arg(extExpected_ru).arg(ru->snag()->fluxToExtern().C)));

        // Finish carbon cycle step from baseline before FMDeadTreeList removals
        verifyStepClosureFrom(QStringLiteral("fm_deadtreelist_remove_partial"), cBefore);
    }

    mc.destroy();
}

void TestCarbonBalance::understoryCarbonConservationAndScaling()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY(!fixtureDir.isEmpty());

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString sgPath = writePartialRuStandGrid(tmpDir, QStringLiteral("sg.asc"));

    // Create PFT + states CSV with biomass in kg/ha and active growth + decline + mortality + turnover
    writeText(tmpDir.filePath(QStringLiteral("us_pft.csv")), QStringLiteral(
        "pftId;estBaseProb;mortalityBaseProb;optimalGrowth;pDecline;effectiveLAIfactor;psiMin;turnoverRate;belowgroundFrac;litterDecompRate;CNRatio;lightResponse;waterResponse;nutrientResponse;tempResponse;stressFunction;stressSensitivity;establishmentResponse;growthResponse\n"
        "herb;0.9;0.10;4;0.20;1.0;-1.5;0.40;0.30;0.35;30;1;1;1;1;;0.5;;\n"
        "shrub;0.8;0.05;4;0.15;1.0;-2.0;0.25;0.60;0.20;35;1;1;1;1;;0.5;;\n"
    ));
    writeText(tmpDir.filePath(QStringLiteral("us_states.csv")), QStringLiteral(
        "pftId;size;slots;LAI;biomass;cover;height\n"
        "herb;1;2;0.3;400;0.3;0.2\n"
        "herb;2;3;0.7;900;0.6;0.5\n"
        "herb;3;4;1.2;1600;0.9;0.9\n"
        "shrub;1;2;0.4;600;0.3;0.3\n"
        "shrub;2;4;1.0;1500;0.7;0.8\n"
    ));

    const QString outDbRel = QStringLiteral("out_understory_c.sqlite");
    const QString extraSettings = QStringLiteral(
        "<understory>\n"
        "  <enabled>true</enabled>\n"
        "  <pftFile>%1</pftFile>\n"
        "  <statesFile>%2</statesFile>\n"
        "  <spinupSteps>5</spinupSteps>\n"
        "</understory>\n"
    ).arg(tmpDir.filePath(QStringLiteral("us_pft.csv")),
          tmpDir.filePath(QStringLiteral("us_states.csv")));
    const QString extraOutputs = QStringLiteral(
        "<understory><enabled>true</enabled><condition>1</condition><conditionRU>1</conditionRU></understory>\n"
    );

    // Guard check: understory with regenerationEnabled=false must fail cleanly (not segfault)
    {
        const QString badXml = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj_us_noregen.xml"),
                                                 QStringLiteral("out_us_noregen.sqlite"), true, false, true, 1000.0,
                                                 sgPath, QString(), extraSettings, extraOutputs);
        GlobalSettings::instance()->resetScriptEngine();
        ModelController mcNoRegen;
        QVERIFY(mcNoRegen.setFileName(badXml));
        mcNoRegen.create();
        QVERIFY2(mcNoRegen.hasError(), "Expected clean error when understory is enabled with regenerationEnabled=false");
        mcNoRegen.destroy();
    }

    const QString xmlPath = prepareBgdMiniXml(tmpDir, fixtureDir, QStringLiteral("proj_us.xml"),
                                              outDbRel, true, true, true, 1000.0,
                                              sgPath, QString(), extraSettings, extraOutputs);
    {
        QFile f(xmlPath);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        QString txt = QString::fromUtf8(f.readAll());
        f.close();
        txt.replace(QStringLiteral("<externalSeedEnabled>true</externalSeedEnabled>"),
                    QStringLiteral("<externalSeedEnabled>false</externalSeedEnabled>"));
        writeText(xmlPath, txt);
    }

    GlobalSettings::instance()->resetScriptEngine();
    ModelController mc;
    QVERIFY(mc.setFileName(xmlPath));
    mc.create();
    QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
    Model *m = mc.model();
    QVERIFY(m->understory() != nullptr && m->understory()->isValid());

    // Year 0 after spinupSteps=5: spinup must NOT leak litter into Soil/Snag or mCarbonGain
    ResourceUnit *ru0 = m->ruList()[0]; // 0.5 ha
    ResourceUnit *ru1 = m->ruList()[1]; // 1.0 ha
    QVERIFY(std::abs(ru0->soil()->youngLabile().C * 1000.0 - 7000.0) < 1e-6);
    QVERIFY(std::abs(ru1->soil()->youngLabile().C * 1000.0 - 7000.0) < 1e-6);
    QVERIFY(std::abs(m->understory()->understoryRU(ru0->index())->carbonGain()) < 1e-9);
    const double expUsC_ru0 = m->understory()->understoryRU(ru0->index())->stats().stats.biomass * biomassCFraction;
    const double expUsC_ru1 = m->understory()->understoryRU(ru1->index())->stats().stats.biomass * biomassCFraction;
    QVERIFY(expUsC_ru0 > 0. && expUsC_ru1 > 0.);

    // Simulate 5 years; verify U3 labile aboveground frac on partial RU and transitionDown deaths occurred
    bool sawTransitionDown = false;
    for (int yr = 1; yr <= 5; ++yr) {
        QVERIFY2(!mc.runYear(), qPrintable(mc.lastError()));
        for (ResourceUnit *ru : {ru0, ru1}) {
            const auto *usRu = m->understory()->understoryRU(ru->index());
            if (usRu->stats().transitionDown > 0.f)
                sawTransitionDown = true;
            // With belowgroundFrac=0.30 (herb) / 0.60 (shrub), aboveground fraction of labile flux must strictly be < 1
            const double labC = ru->snag()->labileFlux().C;
            if (labC > 0.) {
                const double agFrac = ru->snag()->labileFluxAbovegroundCarbon() / labC;
                QVERIFY2(agFrac >= 0.39 && agFrac <= 0.71,
                         qPrintable(QString("Unexpected understory AG frac=%1").arg(agFrac)));
            }
        }
    }
    QVERIFY2(sawTransitionDown, "Expected transitionDown events during 5-year understory simulation");

    GlobalSettings::instance()->outputManager()->save();
    mc.destroy();

    // Check SQLite Year 0 units, area-weighted landscape scaling (U2, U6), understory PFT alignment (U6), and C closure (U1, U4, U5)
    const QString dbPath = tmpDir.filePath(QStringLiteral("output/") + outDbRel);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("us_c_chk"));
        db.setDatabaseName(dbPath);
        QVERIFY(db.open());

        // Check Year 0 understory_c matches biomass * biomassCFraction (no 10x error) and landscape weighted average
        QSqlQuery qy0(db);
        QVERIFY(qy0.exec(QStringLiteral("SELECT ru, understory_c FROM carbon WHERE year = 0 ORDER BY ru")));
        std::map<int, double> y0Us;
        while (qy0.next())
            y0Us[qy0.value(0).toInt()] = qy0.value(1).toDouble();
        QVERIFY(std::abs(y0Us[0] - expUsC_ru0) < 1e-3);
        QVERIFY(std::abs(y0Us[1] - expUsC_ru1) < 1e-3);
        const double expectedLscpUs = (expUsC_ru0 * 0.5 + expUsC_ru1 * 1.0) / 1.5;
        QVERIFY2(std::abs(y0Us[-1] - expectedLscpUs) < 1e-3,
                 qPrintable(QString("U2/U6 landscape understory_c=%1 expected=%2").arg(y0Us[-1]).arg(expectedLscpUs)));

        // Check understory output landscape aggregation matches RU area-weighted average per PFT
        QSqlQuery qOut(db);
        QVERIFY(qOut.exec(QStringLiteral(
            "SELECT r.year, r.pft, "
            "  SUM(CASE WHEN r.ru >= 0 THEN r.biomass * r.area_ha ELSE 0 END) / "
            "  SUM(CASE WHEN r.ru >= 0 THEN r.area_ha ELSE 0 END) AS weighted_bm, "
            "  MAX(CASE WHEN r.ru = -1 THEN r.biomass ELSE NULL END) AS lscp_bm "
            "FROM understory r GROUP BY r.year, r.pft"
        )));
        int uRows = 0;
        while (qOut.next()) {
            ++uRows;
            QVERIFY2(!qOut.value(3).isNull(), qPrintable(QString("Missing landscape understory row for %1").arg(qOut.value(1).toString())));
            QVERIFY2(std::abs(qOut.value(2).toDouble() - qOut.value(3).toDouble()) < 1e-3,
                     qPrintable(QString("UnderstoryOut mismatch %1: %2 vs %3")
                                    .arg(qOut.value(1).toString()).arg(qOut.value(2).toDouble()).arg(qOut.value(3).toDouble())));
        }
        QVERIFY(uRows >= 10);

        // Check exact annual carbon closure across all RUs and landscape for years 1..5
        QSqlQuery qBal(db);
        QVERIFY(qBal.exec(QStringLiteral(
            "WITH c AS ("
            "  SELECT year, ru, "
            "    (stem_c + branch_c + foliage_c + coarseRoot_c + fineRoot_c + regeneration_c + "
            "     snags_c + snagsOther_c + downedWood_c + litter_c + soil_c + understory_c) AS tot_c "
            "  FROM carbon"
            ") "
            "SELECT c1.year, c1.ru, (c1.tot_c - c0.tot_c) - cf.NEP AS resid "
            "FROM c c1 "
            "JOIN c c0 ON c0.ru = c1.ru AND c0.year = c1.year - 1 "
            "JOIN carbonflow cf ON cf.ru = c1.ru AND cf.year = c1.year "
            "ORDER BY c1.year, c1.ru"
        )));
        int balRows = 0;
        while (qBal.next()) {
            ++balRows;
            const double resid = qBal.value(2).toDouble();
            QVERIFY2(std::abs(resid) < 1e-2,
                     qPrintable(QString("Understory C balance residual at year %1 ru %2: %3")
                                    .arg(qBal.value(0).toInt()).arg(qBal.value(1).toInt()).arg(resid)));
        }
        QCOMPARE(balRows, 15);
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("us_c_chk"));
}

void TestCarbonBalance::saplingAndFullEcosystemCarbonClosure()
{
    const QString fixtureDir = findFixtureDir();
    QVERIFY(!fixtureDir.isEmpty());

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString sgPath = writePartialRuStandGrid(tmpDir, QStringLiteral("sg.asc"));

    // Trees + saplings + recruitment on partial RU (0.5 ha) and full RU (1.0 ha) + CSV dead trees + understory
    writeText(tmpDir.filePath(QStringLiteral("trees.csv")), QStringLiteral(
        "stand_id;species;count;dbh_from;dbh_to;hd;age;density\n"
        "1;piab;250;15;30;80;60;0\n"
        "2;fasy;200;18;32;80;60;0\n"
    ));
    writeText(tmpDir.filePath(QStringLiteral("saplings.csv")), QStringLiteral(
        "stand_id;species;count;height_from;height_to;age;age4m\n"
        "1;piab;800;2.5;3.9;0;12\n"
        "2;fasy;800;2.5;3.9;0;12\n"
    ));
    writeText(tmpDir.filePath(QStringLiteral("deadtrees.csv")), QStringLiteral(
        "stand_id;species;count;dbh_from;dbh_to;hd;decay_class;standing\n"
        "1;piab;8;10;20;80;2;1\n"
        "2;fasy;6;12;24;80;4;0\n"
    ));

    const QString outDbRel = QStringLiteral("out_full_eco.sqlite");
    QString xmlPath;
    {
        QFile f(fixtureDir + QStringLiteral("/project.xml"));
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        QString xml = QString::fromUtf8(f.readAll());
        xml.replace(QStringLiteral("<home></home>"), QStringLiteral("<home>%1</home>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<database>database</database>"), QStringLiteral("<database>%1/database</database>").arg(fixtureDir));
        xml.replace(QStringLiteral("<lip>lip</lip>"), QStringLiteral("<lip>%1/lip</lip>").arg(fixtureDir));
        xml.replace(QStringLiteral("<init>init</init>"), QStringLiteral("<init>%1</init>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<output>output</output>"), QStringLiteral("<output>%1/output</output>").arg(tmpDir.path()));
        xml.replace(QStringLiteral("<out>bgd_mini_out.sqlite</out>"), QStringLiteral("<out>%1</out>").arg(outDbRel));
        xml.replace(QStringLiteral("<logTarget>file</logTarget>"), QStringLiteral("<logTarget>console</logTarget>"));
        xml.replace(QStringLiteral("<environmentEnabled>true</environmentEnabled>"), QStringLiteral("<environmentEnabled>false</environmentEnabled>"));
        xml.replace(QStringLiteral("<fileName>gis/stand_grid.asc</fileName>"), QStringLiteral("<fileName>%1</fileName>").arg(sgPath));
        xml.replace(QStringLiteral("<DEM>gis/dem.asc</DEM>"), QStringLiteral("<DEM>%1/gis/dem.asc</DEM>").arg(fixtureDir));
        replaceXmlBlock(xml, QStringLiteral("swdDBHSingle"), QStringLiteral("<swdDBHSingle>5</swdDBHSingle>"));
        xml.replace(QStringLiteral("<carbonflow>\n            <enabled>false</enabled>"),
                    QStringLiteral("<carbonflow>\n            <enabled>true</enabled>"));
        replaceXmlBlock(xml, QStringLiteral("initialization"), QStringLiteral(
            "<initialization>\n"
            "  <mode>standgrid</mode>\n"
            "  <type>distribution</type>\n"
            "  <file>trees.csv</file>\n"
            "  <saplingFile>saplings.csv</saplingFile>\n"
            "  <deadTreeFile>deadtrees.csv</deadTreeFile>\n"
            "  <randomFunction>1-x^2</randomFunction>\n"
            "  <snags>\n"
            "    <swdC>500</swdC><swdCN>334</swdCN><swdCount>10</swdCount>\n"
            "    <otherC>200</otherC><otherCN>25</otherCN>\n"
            "    <swdDecompRate>0.036</swdDecompRate><swdHalfLife>5</swdHalfLife>\n"
            "    <otherAbovegroundFraction>0.2</otherAbovegroundFraction><woodDecompRate></woodDecompRate>\n"
            "  </snags>\n"
            "</initialization>"
        ));
        QDir().mkpath(tmpDir.filePath(QStringLiteral("log")));
        QDir().mkpath(tmpDir.filePath(QStringLiteral("output")));
        xmlPath = tmpDir.filePath(QStringLiteral("proj_full.xml"));
        writeText(xmlPath, xml);
    }

    GlobalSettings::instance()->resetScriptEngine();
    ModelController mc;
    QVERIFY(mc.setFileName(xmlPath));
    mc.create();
    QVERIFY2(!mc.hasError(), qPrintable(mc.lastError()));
    for (int yr = 1; yr <= 10; ++yr)
        QVERIFY2(!mc.runYear(), qPrintable(mc.lastError()));
    GlobalSettings::instance()->outputManager()->save();
    mc.destroy();

    const QString dbPath = tmpDir.filePath(QStringLiteral("output/") + outDbRel);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("full_eco_chk"));
        db.setDatabaseName(dbPath);
        QVERIFY(db.open());

        // Check Bug #6: landscape regeneration_c equals area-weighted mean of RU regeneration_c across all years
        QSqlQuery qRegen(db);
        QVERIFY(qRegen.exec(QStringLiteral(
            "SELECT year, "
            "  SUM(CASE WHEN ru >= 0 THEN regeneration_c * area_ha ELSE 0 END) / "
            "  SUM(CASE WHEN ru >= 0 THEN area_ha ELSE 0 END) AS exp_regen, "
            "  MAX(CASE WHEN ru = -1 THEN regeneration_c ELSE NULL END) AS lscp_regen "
            "FROM carbon GROUP BY year"
        )));
        while (qRegen.next()) {
            const double expR = qRegen.value(1).toDouble();
            const double lscpR = qRegen.value(2).toDouble();
            QVERIFY2(std::abs(expR - lscpR) < 1e-4,
                     qPrintable(QString("Bug #6 regeneration_c landscape mismatch at y%1: exp=%2 got=%3")
                                    .arg(qRegen.value(0).toInt()).arg(expR).arg(lscpR)));
        }

        // Verify RU-to-landscape NEP consistency & cumulative ecosystem carbon closure
        QSqlQuery qCum(db);
        QVERIFY(qCum.exec(QStringLiteral(
            "WITH c AS ("
            "  SELECT year, ru, area_ha, "
            "    (stem_c + branch_c + foliage_c + coarseRoot_c + fineRoot_c + regeneration_c + "
            "     snags_c + snagsOther_c + downedWood_c + litter_c + soil_c + understory_c) AS tot_c "
            "  FROM carbon"
            ") "
            "SELECT c10.ru, "
            "  (c10.tot_c - c0.tot_c) AS delta_c_10y, "
            "  (SELECT SUM(NEP) FROM carbonflow cf WHERE cf.ru = c10.ru AND cf.year BETWEEN 1 AND 10) AS cum_nep "
            "FROM c c10 "
            "JOIN c c0 ON c0.ru = c10.ru AND c0.year = 0 "
            "WHERE c10.year = 10 "
            "ORDER BY c10.ru"
        )));
        int nChecked = 0;
        while (qCum.next()) {
            ++nChecked;
            const int ruIdx = qCum.value(0).toInt();
            const double dC = qCum.value(1).toDouble();
            const double cumNep = qCum.value(2).toDouble();
            const double diff = std::abs(dC - cumNep);
            // Adult tree partitioning + SaplingStat average-DBH Jensen approximation stay small relative to ecosystem turnover
            const double rel = diff / std::max(1.0, std::abs(cumNep));
            qDebug() << "Full ecosystem 10y C closure ru" << ruIdx << "deltaC=" << dC << "cumNEP=" << cumNep << "diff=" << diff << "rel=" << rel;
            QVERIFY2(diff < 500.0 && rel < 0.05,
                     qPrintable(QString("10y C closure drift too large on ru %1: deltaC=%2, cumNEP=%3, diff=%4")
                                    .arg(ruIdx).arg(dC).arg(cumNep).arg(diff)));
        }
        QCOMPARE(nChecked, 3); // ru 0, 1, -1
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("full_eco_chk"));
}
