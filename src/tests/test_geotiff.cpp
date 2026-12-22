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

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#endif

#include "test_geotiff.h"

#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "geotiff.h"
#include "gisgrid.h"
#include "grid.h"
#include "tiffio.h"

namespace {

constexpr uint32_t TAG_MODELPIXELSCALE    = 33550;
constexpr uint32_t TAG_MODELTIEPOINT      = 33922;
constexpr uint32_t TAG_MODELTRANSFORMATION = 34264;
constexpr uint32_t TAG_GEOKEYDIRECTORY    = 34735;
constexpr uint32_t TAG_GDAL_NODATA        = 42113;

TIFF *openSynthTiff(const QString &path, const char *mode)
{
#ifdef _WIN32
    const std::wstring w = path.toStdWString();
    return TIFFOpenW(w.c_str(), mode);
#else
    return TIFFOpen(path.toUtf8().constData(), mode);
#endif
}

struct SampleStruct {
    double val;
    int16_t tag;
};

} // namespace

void TestGeoTIFF::initTestCase()
{
    setupGISTransformation(0.0, 0.0, 0.0, 0.0);
    GeoTIFF::clearProjection();

    // Ensure GeoTIFF's std::call_once tag extender is registered before any direct tiffio.h calls
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    GeoTIFF warmup;
    warmup.initialize(1, 1, 0.0, 10.0, 10.0, GeoTIFF::DTFLOAT, -9999.0);
    warmup.setValue(0, 0, 1.0f);
    QVERIFY(warmup.saveToFile(tmpDir.filePath("warmup.tif").toUtf8().toStdString()));
    GeoTIFF::clearProjection();
}

void TestGeoTIFF::cleanup()
{
    GeoTIFF::clearProjection();
    setupGISTransformation(0.0, 0.0, 0.0, 0.0);
}

void TestGeoTIFF::roundTripAllTypesAndOrientation()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Asymmetric 5 x 3 grid to catch x/y swap or N-S inversion
    const QRectF rect(1000.0, 2000.0, 50.0, 30.0); // left=1000, bottom_y=2000, width=50, height=30
    const float cs = 10.0f;

    // 1. Grid<double>
    {
        Grid<double> src(rect, cs);
        for (int y = 0; y < src.sizeY(); ++y)
            for (int x = 0; x < src.sizeX(); ++x)
                src.valueAtIndex(x, y) = 100.0 * y + x + 0.25;

        const QString path = tmpDir.filePath("rt_double.tif");
        QVERIFY(gridToFile(src, path));

        Grid<double> dst;
        QVERIFY(dst.loadGridFromFile(path));
        QCOMPARE(dst.sizeX(), 5);
        QCOMPARE(dst.sizeY(), 3);
        QCOMPARE(dst.cellsize(), cs);
        QCOMPARE(dst.metricRect(), src.metricRect());
        QCOMPARE(dst.constValueAtIndex(0, 0), 0.25);
        QCOMPARE(dst.constValueAtIndex(4, 0), 4.25);
        QCOMPARE(dst.constValueAtIndex(0, 2), 200.25);
        QCOMPARE(dst.constValueAtIndex(4, 2), 204.25);
        QCOMPARE(dst.constValueAtIndex(2, 1), 102.25);
    }

    // 2. Grid<float>
    {
        Grid<float> src(rect, cs);
        for (int y = 0; y < src.sizeY(); ++y)
            for (int x = 0; x < src.sizeX(); ++x)
                src.valueAtIndex(x, y) = static_cast<float>(10 * y + x + 0.5f);

        const QString path = tmpDir.filePath("rt_float.TIFF"); // also test .TIFF case-insensitivity
        QVERIFY(gridToFile(src, path));

        Grid<float> dst;
        QVERIFY(dst.loadGridFromFile(path));
        QCOMPARE(dst.sizeX(), 5);
        QCOMPARE(dst.sizeY(), 3);
        QCOMPARE(dst.metricRect(), src.metricRect());
        QCOMPARE(dst.constValueAtIndex(0, 0), 0.5f);
        QCOMPARE(dst.constValueAtIndex(4, 0), 4.5f);
        QCOMPARE(dst.constValueAtIndex(0, 2), 20.5f);
        QCOMPARE(dst.constValueAtIndex(4, 2), 24.5f);
    }

    // 3. Grid<int>
    {
        Grid<int> src(rect, cs);
        for (int y = 0; y < src.sizeY(); ++y)
            for (int x = 0; x < src.sizeX(); ++x)
                src.valueAtIndex(x, y) = 1000 * y + x - 500;

        const QString path = tmpDir.filePath("rt_int.tif");
        QVERIFY(gridToFile(src, path));

        Grid<int> dst;
        QVERIFY(dst.loadGridFromFile(path));
        QCOMPARE(dst.sizeX(), 5);
        QCOMPARE(dst.sizeY(), 3);
        QCOMPARE(dst.metricRect(), src.metricRect());
        QCOMPARE(dst.constValueAtIndex(0, 0), -500);
        QCOMPARE(dst.constValueAtIndex(4, 0), -496);
        QCOMPARE(dst.constValueAtIndex(0, 2), 1500);
        QCOMPARE(dst.constValueAtIndex(4, 2), 1504);
    }

    // 4. Grid<int16_t>
    {
        Grid<int16_t> src(rect, cs);
        for (int y = 0; y < src.sizeY(); ++y)
            for (int x = 0; x < src.sizeX(); ++x)
                src.valueAtIndex(x, y) = static_cast<int16_t>(100 * y + x - 50);

        const QString path = tmpDir.filePath("rt_int16.tif");
        QVERIFY(gridToFile(src, path));

        GeoTIFF tif;
        tif.loadImage(path.toUtf8().toStdString());
        QCOMPARE(tif.dataType(), GeoTIFF::DTSINT16);
        QCOMPARE(tif.ncol(), uint32_t(5));
        QCOMPARE(tif.nrow(), uint32_t(3));
        std::vector<int32_t> vals(15);
        tif.copyToInt32(vals.data(), -9999);
        QCOMPARE(vals[0], -50);        // (0, 0) south-west
        QCOMPARE(vals[4], -46);        // (4, 0) south-east
        QCOMPARE(vals[2 * 5 + 0], 150); // (0, 2) north-west
        QCOMPARE(vals[2 * 5 + 4], 154); // (4, 2) north-east
    }

    // 5. Grid<char> (used by FireModule::mBorderGrid)
    {
        Grid<char> src(rect, cs);
        src.initialize(0);
        src.valueAtIndex(0, 0) = 1;
        src.valueAtIndex(4, 2) = 2;

        const QString path = tmpDir.filePath("rt_char.tif");
        QVERIFY(gridToFile(src, path));

        GeoTIFF tif;
        tif.loadImage(path.toUtf8().toStdString());
        QVERIFY(tif.dataType() == GeoTIFF::DTSINT8 || tif.dataType() == GeoTIFF::DTUINT8);
        std::vector<int32_t> vals(15);
        tif.copyToInt32(vals.data(), -1);
        QCOMPARE(vals[0], 1);
        QCOMPARE(vals[1], 0);
        QCOMPARE(vals[2 * 5 + 4], 2);
    }

    // 6. Value-function overload
    {
        Grid<SampleStruct> src(rect, cs);
        for (int y = 0; y < src.sizeY(); ++y)
            for (int x = 0; x < src.sizeX(); ++x)
                src.valueAtIndex(x, y) = { 10.0 * y + x, static_cast<int16_t>(y * 10 + x) };

        const QString path = tmpDir.filePath("rt_lambda.tif");
        QVERIFY((gridToFile<SampleStruct, float>(src, path, [](const SampleStruct &s) {
            return static_cast<float>(s.val);
        })));

        Grid<float> dst;
        QVERIFY(dst.loadGridFromFile(path));
        QCOMPARE(dst.constValueAtIndex(0, 0), 0.0f);
        QCOMPARE(dst.constValueAtIndex(4, 2), 24.0f);
    }
}

void TestGeoTIFF::asciiOnlyExportWithoutTemplate()
{
    // Simulate a project that never loaded any .tif template
    GeoTIFF::clearProjection();
    QVERIFY(!GeoTIFF::defaultCrs().isValid());

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QRectF rect(500.0, 1000.0, 40.0, 20.0);

    Grid<float> fg(rect, 10.0f);
    fg.initialize(3.5f);
    const QString fPath = tmpDir.filePath("notemplate_f.tif");
    QVERIFY(gridToFile(fg, fPath));

    Grid<double> dg(rect, 10.0f);
    dg.initialize(7.25);
    const QString dPath = tmpDir.filePath("notemplate_d.tif");
    QVERIFY(gridToFile(dg, dPath));

    Grid<int> ig(rect, 10.0f);
    ig.initialize(42);
    const QString iPath = tmpDir.filePath("notemplate_i.tif");
    QVERIFY(gridToFile(ig, iPath));

    for (const QString &p : {fPath, dPath, iPath}) {
        GeoTIFF inspect;
        inspect.loadImage(p.toUtf8().toStdString());
        QCOMPARE(inspect.ox(), 500.0);
        QCOMPARE(inspect.oy(), 1020.0);
        QCOMPARE(inspect.cellsize(), 10.0);
        QCOMPARE(inspect.ncol(), uint32_t(4));
        QCOMPARE(inspect.nrow(), uint32_t(2));
        QVERIFY(inspect.hasNoData());
        QVERIFY(!inspect.crs().isValid());
    }
}

void TestGeoTIFF::multiResolutionAndCrsPreservation()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Build a 100m template GeoTIFF with EPSG:32633 + custom double & ascii params
    GeoCrs customCrs = GeoCrs::fromEpsg(32633);
    customCrs.geoDoubleParams = {298.257223563, 6378137.0};
    customCrs.geoAsciiParams = "WGS 84 / UTM zone 33N|";

    const QString tplPath = tmpDir.filePath("template_100m.tif");
    {
        GeoTIFF tpl;
        tpl.initialize(2, 2, 500000.0, 5200200.0, 100.0, GeoTIFF::DTDOUBLE, -9999.0);
        tpl.setCrs(customCrs);
        for (uint32_t y = 0; y < 2; ++y)
            for (uint32_t x = 0; x < 2; ++x)
                tpl.setValue(x, y, 1.0);
        QVERIFY(tpl.saveToFile(tplPath.toUtf8().toStdString()));
    }

    // Clear projection, then load 100m template -> caches CRS only
    GeoTIFF::clearProjection();
    Grid<double> loadedTpl;
    QVERIFY(loadedTpl.loadGridFromFile(tplPath));
    QCOMPARE(GeoTIFF::defaultCrs().epsgCode(), 32633);
    QCOMPARE(GeoTIFF::defaultCrs().geoDoubleParams, customCrs.geoDoubleParams);
    QCOMPARE(GeoTIFF::defaultCrs().geoAsciiParams, customCrs.geoAsciiParams);

    // Export 2m, 10m, and 100m grids with completely different origins
    struct TargetSpec {
        QString name;
        double left;
        double bottom;
        float cs;
        int nx;
        int ny;
    };
    const QList<TargetSpec> specs = {
        {"out_2m.tif",   500100.0, 5200200.0, 2.0f,   15, 11},
        {"out_10m.tif",  500200.0, 5200400.0, 10.0f,  7,  5},
        {"out_100m.tif", 501000.0, 5201000.0, 100.0f, 4,  3}
    };

    for (const TargetSpec &s : specs) {
        Grid<float> g(QRectF(s.left, s.bottom, s.nx * s.cs, s.ny * s.cs), s.cs);
        g.initialize(12.5f);
        const QString outPath = tmpDir.filePath(s.name);
        QVERIFY(gridToFile(g, outPath));

        GeoTIFF verify;
        verify.loadImage(outPath.toUtf8().toStdString());
        QCOMPARE(verify.cellsize(), static_cast<double>(s.cs));
        QCOMPARE(verify.ox(), s.left);
        QCOMPARE(verify.oy(), s.bottom + s.ny * s.cs);
        QCOMPARE(verify.ncol(), static_cast<uint32_t>(s.nx));
        QCOMPARE(verify.nrow(), static_cast<uint32_t>(s.ny));
        QCOMPARE(verify.crs(), customCrs);
    }
}

void TestGeoTIFF::epsgConfigAndClashHandling()
{
    // GeoCrs helpers & description()
    QCOMPARE(GeoCrs().description(), std::string("none"));

    const GeoCrs proj = GeoCrs::fromEpsg(32633);
    QCOMPARE(proj.epsgCode(), 32633);
    QVERIFY(!proj.isPixelIsPoint());
    QCOMPARE(proj.description(), std::string("EPSG:32633 (Projected, PixelIsArea)"));

    const GeoCrs geog = GeoCrs::fromEpsg(4326, true);
    QCOMPARE(geog.epsgCode(), 4326);
    QCOMPARE(geog.description(), std::string("EPSG:4326 (Geographic, PixelIsArea)"));

    {
        GeoCrs withCitation;
        withCitation.geoAsciiParams = "WGS 84 / UTM zone 33N|";
        withCitation.geoKeyDirectory = {
            1, 1, 0, 5,
            1024, 0, 1, 1,
            1025, 0, 1, 1,
            3072, 0, 1, 32633,
            3073, 34737, static_cast<uint16_t>(withCitation.geoAsciiParams.size()), 0,
            3076, 0, 1, 9001
        };
        QCOMPARE(withCitation.description(),
                 std::string("EPSG:32633, \"WGS 84 / UTM zone 33N\" (Projected, PixelIsArea, units: m)"));
    }

    {
        GeoCrs customProj;
        customProj.geoAsciiParams = "MGI Austria|";
        customProj.geoKeyDirectory = {
            1, 1, 0, 5,
            1024, 0, 1, 1,
            1025, 0, 1, 1,
            1026, 34737, static_cast<uint16_t>(customProj.geoAsciiParams.size()), 0,
            2048, 0, 1, 4312,
            3072, 0, 1, 32767
        };
        const std::string customDesc = customProj.description();
        QVERIFY(customDesc.find("custom/user-defined (Geog EPSG:4312)") != std::string::npos);
        QVERIFY(customDesc.find("\"MGI Austria\"") != std::string::npos);
    }

    QCOMPARE(GeoCrs::parseEpsgString("32633"), 32633);
    QCOMPARE(GeoCrs::parseEpsgString("EPSG:32633"), 32633);
    QCOMPARE(GeoCrs::parseEpsgString("  epsg:31255  "), 31255);
    QCOMPARE(GeoCrs::parseEpsgString(""), 0);
    QCOMPARE(GeoCrs::parseEpsgString("0"), 0);

    for (const char *bad : {"abc", "EPSG:", "EPSG:0", "-1", "32767", "70000", "32633xyz"}) {
        bool threw = false;
        try {
            GeoCrs::parseEpsgString(bad);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY2(threw, bad);
    }

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Create a GeoTIFF tagged with EPSG:25833
    const QString clashPath = tmpDir.filePath("epsg_25833.tif");
    {
        GeoTIFF src;
        src.initialize(2, 2, 300000.0, 5200020.0, 10.0, GeoTIFF::DTFLOAT, -9999.0);
        src.setCrs(GeoCrs::fromEpsg(25833));
        src.setValue(0, 0, 5.0f);
        QVERIFY(src.saveToFile(clashPath.toUtf8().toStdString()));
    }

    // Inferred CRS source tracking vs explicit override
    GeoTIFF::clearProjection();
    QVERIFY(GeoTIFF::defaultCrsSource().empty());
    {
        Grid<float> inferred;
        QVERIFY(inferred.loadGridFromGeoTIFF(clashPath));
        QCOMPARE(GeoTIFF::defaultCrs().epsgCode(), 25833);
        QVERIFY(!GeoTIFF::hasExplicitDefaultCrs());
        QCOMPARE(GeoTIFF::defaultCrsSource(), clashPath.toUtf8().toStdString());
    }

    // Configure explicit EPSG:32633 (like model.world.location.epsg)
    GeoTIFF::setDefaultEpsg(32633);
    QVERIFY(GeoTIFF::hasExplicitDefaultCrs());
    QVERIFY(GeoTIFF::defaultCrsSource().empty());

    // Loading EPSG:25833 must warn (not throw) and preserve explicit EPSG:32633 for exports
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression("EPSG:25833.*EPSG:32633"));
    Grid<float> loaded;
    QVERIFY(loaded.loadGridFromGeoTIFF(clashPath));
    QCOMPARE(GeoTIFF::defaultCrs().epsgCode(), 32633);

    GeoTIFF::clearProjection();
    QVERIFY(GeoTIFF::defaultCrsSource().empty());
    GeoTIFF::setDefaultEpsg(32633);

    const QString exportPath = tmpDir.filePath("exported_keeps_32633.tif");
    QVERIFY(gridToFile(loaded, exportPath));
    GeoTIFF check;
    check.loadImage(exportPath.toUtf8().toStdString());
    QCOMPARE(check.crs().epsgCode(), 32633);
}

void TestGeoTIFF::modelToWorldOffsetMatchesEsriAscii()
{
    setupGISTransformation(500000.0, 5200000.0, 0.0, 0.0);

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Buffered model grid [-60, 160] x [-60, 140] at 10m -> 22 x 20 cells
    FloatGrid src(QRectF(-60.0, -60.0, 220.0, 200.0), 10.0f);
    for (int y = 0; y < src.sizeY(); ++y)
        for (int x = 0; x < src.sizeX(); ++x)
            src.valueAtIndex(x, y) = static_cast<float>(y * 100 + x);
    src.valueAtIndex(3, 5) = FloatGrid::nullValue();

    const QString tifPath = tmpDir.filePath("world_offset.tif");
    const QString ascPath = tmpDir.filePath("world_offset.asc");
    QVERIFY(gridToFile(src, tifPath));
    QVERIFY(gridToFile(src, ascPath));

    FloatGrid fromTif;
    FloatGrid fromAsc;
    QVERIFY(fromTif.loadGridFromFile(tifPath));
    QVERIFY(fromAsc.loadGridFromFile(ascPath));

    QCOMPARE(fromTif.sizeX(), fromAsc.sizeX());
    QCOMPARE(fromTif.sizeY(), fromAsc.sizeY());
    QCOMPARE(fromTif.cellsize(), fromAsc.cellsize());
    QCOMPARE(fromTif.metricRect(), fromAsc.metricRect());

    for (int y = 0; y < fromTif.sizeY(); ++y) {
        for (int x = 0; x < fromTif.sizeX(); ++x) {
            const float tv = fromTif.constValueAtIndex(x, y);
            const float av = fromAsc.constValueAtIndex(x, y);
            if (x == 3 && y == 5) {
                QVERIFY(fromTif.isNull(tv));
                QVERIFY(fromAsc.isNull(av));
            } else {
                QCOMPARE(tv, av);
            }
        }
    }
}

void TestGeoTIFF::nodataReadWriteAndCrossType()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QRectF rect(0.0, 0.0, 30.0, 20.0);

    // 1. nullValue() round-trips for double, float, int
    {
        Grid<double> dg(rect, 10.0f);
        dg.initialize(4.5);
        dg.valueAtIndex(1, 0) = Grid<double>::nullValue();
        dg.valueAtIndex(2, 1) = std::numeric_limits<double>::quiet_NaN();
        const QString p = tmpDir.filePath("nd_double.tif");
        QVERIFY(gridToFile(dg, p));
        Grid<double> out;
        QVERIFY(out.loadGridFromFile(p));
        QCOMPARE(out.constValueAtIndex(0, 0), 4.5);
        QVERIFY(out.isNull(out.constValueAtIndex(1, 0)));
        QVERIFY(out.isNull(out.constValueAtIndex(2, 1)));
    }
    {
        Grid<float> fg(rect, 10.0f);
        fg.initialize(2.25f);
        fg.valueAtIndex(0, 1) = Grid<float>::nullValue();
        const QString p = tmpDir.filePath("nd_float.tif");
        QVERIFY(gridToFile(fg, p));
        Grid<float> out;
        QVERIFY(out.loadGridFromFile(p));
        QCOMPARE(out.constValueAtIndex(2, 0), 2.25f);
        QVERIFY(out.isNull(out.constValueAtIndex(0, 1)));
    }
    {
        Grid<int> ig(rect, 10.0f);
        ig.initialize(77);
        ig.valueAtIndex(2, 0) = Grid<int>::nullValue();
        const QString p = tmpDir.filePath("nd_int.tif");
        QVERIFY(gridToFile(ig, p));
        Grid<int> out;
        QVERIFY(out.loadGridFromFile(p));
        QCOMPARE(out.constValueAtIndex(0, 0), 77);
        QVERIFY(out.isNull(out.constValueAtIndex(2, 0)));
    }

    // 2. Cross-type export: Grid<double> with nullValue() -> DTFLOAT and DTSINT16
    {
        Grid<double> dg(rect, 10.0f);
        dg.initialize(15.0);
        dg.valueAtIndex(1, 1) = Grid<double>::nullValue();

        const QString fPath = tmpDir.filePath("cross_f.tif");
        QVERIFY(gridToFile(dg, fPath, GeoTIFF::DTFLOAT));
        Grid<float> fg;
        QVERIFY(fg.loadGridFromFile(fPath));
        QCOMPARE(fg.constValueAtIndex(0, 0), 15.0f);
        QVERIFY(fg.isNull(fg.constValueAtIndex(1, 1)));

        const QString sPath = tmpDir.filePath("cross_i16.tif");
        QVERIFY(gridToFile(dg, sPath, GeoTIFF::DTSINT16));
        Grid<int> ig;
        QVERIFY(ig.loadGridFromFile(sPath));
        QCOMPARE(ig.constValueAtIndex(0, 0), 15);
        QVERIFY(ig.isNull(ig.constValueAtIndex(1, 1)));
    }

    // 3. Synthetic TIFFs with custom GDAL_NODATA strings
    auto writeSynth2x1 = [&](const QString &name, uint16_t bps, uint16_t fmt,
                             const char *nodataTag, const void *row0Data, QString *outPath) {
        const QString path = tmpDir.filePath(name);
        TIFF *tif = openSynthTiff(path, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(1));
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, fmt);
        TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 10.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 0.0, 10.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        if (nodataTag)
            TIFFSetField(tif, TAG_GDAL_NODATA, nodataTag);
        QVERIFY(TIFFWriteScanline(tif, const_cast<void *>(row0Data), 0, 0) == 1);
        TIFFClose(tif);
        *outPath = path;
    };

    // int32 with "-9999"
    {
        const int32_t px[2] = {-9999, 123};
        QString p;
        writeSynth2x1("nd_s32.tif", 32, SAMPLEFORMAT_INT, "-9999", px, &p);
        QVERIFY(!p.isEmpty());
        Grid<int> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QVERIFY(g.isNull(g.constValueAtIndex(0, 0)));
        QCOMPARE(g.constValueAtIndex(1, 0), 123);
    }

    // float32 with "nan"
    {
        const float px[2] = {std::numeric_limits<float>::quiet_NaN(), 9.5f};
        QString p;
        writeSynth2x1("nd_nan.tif", 32, SAMPLEFORMAT_IEEEFP, "nan", px, &p);
        QVERIFY(!p.isEmpty());
        Grid<float> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QVERIFY(g.isNull(g.constValueAtIndex(0, 0)));
        QCOMPARE(g.constValueAtIndex(1, 0), 9.5f);
    }

    // float32 with "-3.4e38"
    {
        const float px[2] = {-3.4e38f, 4.2f};
        QString p;
        writeSynth2x1("nd_f34e38.tif", 32, SAMPLEFORMAT_IEEEFP, "-3.4e38", px, &p);
        QVERIFY(!p.isEmpty());
        Grid<double> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QVERIFY(g.isNull(g.constValueAtIndex(0, 0)));
        QVERIFY(std::abs(g.constValueAtIndex(1, 0) - 4.2) < 1e-5);
    }

    // uint8 with "255" vs uint8 WITHOUT GDAL_NODATA
    {
        const uint8_t px[2] = {255, 12};
        QString pWith;
        writeSynth2x1("nd_u8_with.tif", 8, SAMPLEFORMAT_UINT, "255", px, &pWith);
        QVERIFY(!pWith.isEmpty());
        Grid<int> gWith;
        QVERIFY(gWith.loadGridFromGeoTIFF(pWith));
        QVERIFY(gWith.isNull(gWith.constValueAtIndex(0, 0)));
        QCOMPARE(gWith.constValueAtIndex(1, 0), 12);

        QString pWithout;
        writeSynth2x1("nd_u8_without.tif", 8, SAMPLEFORMAT_UINT, nullptr, px, &pWithout);
        QVERIFY(!pWithout.isEmpty());
        Grid<int> gWithout;
        QVERIFY(gWithout.loadGridFromGeoTIFF(pWithout));
        QCOMPARE(gWithout.constValueAtIndex(0, 0), 255);
        QCOMPARE(gWithout.constValueAtIndex(1, 0), 12);
    }

    // uint16 with "65535"
    {
        const uint16_t px[2] = {65535, 42};
        QString p;
        writeSynth2x1("nd_u16.tif", 16, SAMPLEFORMAT_UINT, "65535", px, &p);
        QVERIFY(!p.isEmpty());
        Grid<int> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QVERIFY(g.isNull(g.constValueAtIndex(0, 0)));
        QCOMPARE(g.constValueAtIndex(1, 0), 42);
    }
}

void TestGeoTIFF::realWorldCodecsAndTiledLayout()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const uint32_t W = 23;
    const uint32_t H = 19;

    // 1. Uncompressed int16
    {
        const QString p = tmpDir.filePath("codec_none_i16.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, W);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, H);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(16));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_INT);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {5.0, 5.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 100.0, 100.0 + H * 5.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        std::vector<int16_t> row(W);
        for (uint32_t r = 0; r < H; ++r) {
            const uint32_t gy = H - 1 - r;
            for (uint32_t x = 0; x < W; ++x)
                row[x] = static_cast<int16_t>(gy * 100 + x - 300);
            QVERIFY(TIFFWriteScanline(tif, row.data(), r, 0) == 1);
        }
        TIFFClose(tif);

        Grid<int> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QCOMPARE(g.constValueAtIndex(0, 0), -300);
        QCOMPARE(g.constValueAtIndex(22, 18), 18 * 100 + 22 - 300);
    }

    // 2. LZW stripped float (R terra default)
    {
        const QString p = tmpDir.filePath("codec_lzw_f.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, W);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, H);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 10.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 0.0, H * 10.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        std::vector<float> row(W);
        for (uint32_t r = 0; r < H; ++r) {
            const uint32_t gy = H - 1 - r;
            for (uint32_t x = 0; x < W; ++x)
                row[x] = static_cast<float>(gy * 10 + x * 0.25f);
            QVERIFY(TIFFWriteScanline(tif, row.data(), r, 0) == 1);
        }
        TIFFClose(tif);

        Grid<float> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QCOMPARE(g.constValueAtIndex(0, 0), 0.0f);
        QCOMPARE(g.constValueAtIndex(22, 18), 180.0f + 22 * 0.25f);
    }

    // 3. DEFLATE + Predictor 2 (int32)
    {
        const QString p = tmpDir.filePath("codec_deflate_p2_i32.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, W);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, H);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_INT);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE);
        TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 10.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 0.0, H * 10.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        std::vector<int32_t> row(W);
        for (uint32_t r = 0; r < H; ++r) {
            const uint32_t gy = H - 1 - r;
            for (uint32_t x = 0; x < W; ++x)
                row[x] = static_cast<int32_t>(gy * 1000 + x);
            QVERIFY(TIFFWriteScanline(tif, row.data(), r, 0) == 1);
        }
        TIFFClose(tif);

        Grid<int> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QCOMPARE(g.constValueAtIndex(0, 0), 0);
        QCOMPARE(g.constValueAtIndex(22, 18), 18022);
    }

    // 4. DEFLATE + Predictor 3 (float & double)
    {
        const QString pF = tmpDir.filePath("codec_deflate_p3_f.tif");
        const QString pD = tmpDir.filePath("codec_deflate_p3_d.tif");
        {
            Grid<float> src(QRectF(0.0, 0.0, W * 2.0, H * 2.0), 2.0f);
            for (int y = 0; y < src.sizeY(); ++y)
                for (int x = 0; x < src.sizeX(); ++x)
                    src.valueAtIndex(x, y) = std::sin(static_cast<float>(x + y * 0.5f));
            QVERIFY(gridToFile(src, pF));
            Grid<float> dst;
            QVERIFY(dst.loadGridFromGeoTIFF(pF));
            for (int i = 0; i < src.count(); ++i)
                QCOMPARE(dst[i], src[i]);
        }
        {
            Grid<double> src(QRectF(0.0, 0.0, W * 2.0, H * 2.0), 2.0f);
            for (int y = 0; y < src.sizeY(); ++y)
                for (int x = 0; x < src.sizeX(); ++x)
                    src.valueAtIndex(x, y) = std::cos(x * 0.3 + y * 0.7);
            QVERIFY(gridToFile(src, pD));
            Grid<double> dst;
            QVERIFY(dst.loadGridFromGeoTIFF(pD));
            for (int i = 0; i < src.count(); ++i)
                QCOMPARE(dst[i], src[i]);
        }
    }

    // 5. Tiled (16x16 on 23x19 non-multiple raster with DEFLATE)
    {
        const QString p = tmpDir.filePath("tiled_23x19.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        const uint32_t tileW = 16, tileH = 16;
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, W);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, H);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, tileW);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, tileH);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 10.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 200.0, 500.0 + H * 10.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);

        std::vector<float> tileBuf(tileW * tileH, 0.0f);
        for (uint32_t ty = 0; ty < H; ty += tileH) {
            for (uint32_t tx = 0; tx < W; tx += tileW) {
                std::fill(tileBuf.begin(), tileBuf.end(), -1.0f);
                for (uint32_t dy = 0; dy < tileH && (ty + dy) < H; ++dy) {
                    const uint32_t gy = H - 1 - (ty + dy);
                    for (uint32_t dx = 0; dx < tileW && (tx + dx) < W; ++dx) {
                        const uint32_t gx = tx + dx;
                        tileBuf[dy * tileW + dx] = static_cast<float>(gy * 100 + gx);
                    }
                }
                QVERIFY(TIFFWriteTile(tif, tileBuf.data(), tx, ty, 0, 0) > 0);
            }
        }
        TIFFClose(tif);

        Grid<float> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QCOMPARE(g.sizeX(), static_cast<int>(W));
        QCOMPARE(g.sizeY(), static_cast<int>(H));
        QCOMPARE(g.metricRect(), QRectF(200.0, 500.0, W * 10.0, H * 10.0));
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x)
                QCOMPARE(g.constValueAtIndex(static_cast<int>(x), static_cast<int>(y)),
                         static_cast<float>(y * 100 + x));
    }

    // 6. ModelTransformationTag (34264) fallback
    {
        const QString p = tmpDir.filePath("model_transform.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(3));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double mat[16] = {
            25.0,  0.0, 0.0, 4000.0,
             0.0,-25.0, 0.0, 9050.0,
             0.0,  0.0, 0.0,    0.0,
             0.0,  0.0, 0.0,    1.0
        };
        TIFFSetField(tif, TAG_MODELTRANSFORMATION, uint32_t(16), mat);
        float row0[3] = {10.0f, 11.0f, 12.0f};
        float row1[3] = {20.0f, 21.0f, 22.0f};
        QVERIFY(TIFFWriteScanline(tif, row0, 0, 0) == 1);
        QVERIFY(TIFFWriteScanline(tif, row1, 1, 0) == 1);
        TIFFClose(tif);

        Grid<float> g;
        QVERIFY(g.loadGridFromGeoTIFF(p));
        QCOMPARE(g.cellsize(), 25.0f);
        QCOMPARE(g.metricRect(), QRectF(4000.0, 9000.0, 75.0, 50.0));
        QCOMPARE(g.constValueAtIndex(0, 0), 20.0f);
        QCOMPARE(g.constValueAtIndex(2, 1), 12.0f);
    }

    // 7. PixelIsPoint (GTRasterTypeGeoKey = 2) half-pixel adjustment
    {
        const QString p = tmpDir.filePath("pixel_is_point.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 10.0, 0.0};
        // Center of top-left pixel is (105, 215) -> area corner should become (100, 220)
        const double tie[6] = {0.0, 0.0, 0.0, 105.0, 215.0, 0.0};
        const uint16_t geoKeys[16] = {
            1, 1, 0, 3,
            1024, 0, 1, 1,
            1025, 0, 1, 2, // RasterPixelIsPoint
            3072, 0, 1, 32633
        };
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        TIFFSetField(tif, TAG_GEOKEYDIRECTORY, uint32_t(16), geoKeys);
        float row0[2] = {1.0f, 2.0f};
        float row1[2] = {3.0f, 4.0f};
        QVERIFY(TIFFWriteScanline(tif, row0, 0, 0) == 1);
        QVERIFY(TIFFWriteScanline(tif, row1, 1, 0) == 1);
        TIFFClose(tif);

        GeoTIFF inspect;
        inspect.loadImage(p.toUtf8().toStdString());
        QCOMPARE(inspect.ox(), 100.0);
        QCOMPARE(inspect.oy(), 220.0);
    }
}

void TestGeoTIFF::gisGridIntegrationAndErrorHandling()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // 1. GisGrid::loadFromFile on GeoTIFF
    {
        Grid<int> src(QRectF(100.0, 200.0, 30.0, 20.0), 10.0f);
        src.valueAtIndex(0, 0) = 5;
        src.valueAtIndex(1, 0) = 10;
        src.valueAtIndex(2, 0) = Grid<int>::nullValue();
        src.valueAtIndex(0, 1) = 15;
        src.valueAtIndex(1, 1) = 20;
        src.valueAtIndex(2, 1) = 25;

        const QString p = tmpDir.filePath("gisgrid_in.tif");
        QVERIFY(gridToFile(src, p));

        GisGrid gg;
        QVERIFY(gg.loadFromFile(p));
        QCOMPARE(gg.cols(), 3);
        QCOMPARE(gg.rows(), 2);
        QCOMPARE(gg.cellSize(), 10.0);
        QCOMPARE(gg.origin(), QPointF(100.0, 200.0));
        QCOMPARE(gg.value(QPointF(105.0, 205.0)), 5.0);
        QCOMPARE(gg.value(QPointF(125.0, 205.0)), -1.0); // null mapped to -1
        QCOMPARE(gg.value(QPointF(125.0, 215.0)), 25.0);
    }

    // 2. Missing file -> throws
    {
        Grid<double> g;
        bool threw = false;
        try {
            g.loadGridFromGeoTIFF(tmpDir.filePath("does_not_exist.tif"));
        } catch (const IException &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    // 3. Corrupt / non-TIFF file -> throws
    {
        const QString badPath = tmpDir.filePath("corrupt.tif");
        QFile f(badPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not a tiff file at all");
        f.close();

        GeoTIFF tif;
        bool threw = false;
        try {
            tif.loadImage(badPath.toUtf8().toStdString());
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    // 4. Non-square pixels -> throws
    {
        const QString p = tmpDir.filePath("nonsquare.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        const double scale[3] = {10.0, 12.0, 0.0};
        const double tie[6] = {0.0, 0.0, 0.0, 0.0, 24.0, 0.0};
        TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), scale);
        TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tie);
        float row[2] = {1.0f, 2.0f};
        TIFFWriteScanline(tif, row, 0, 0);
        TIFFWriteScanline(tif, row, 1, 0);
        TIFFClose(tif);

        GeoTIFF inspect;
        bool threw = false;
        try {
            inspect.loadImage(p.toUtf8().toStdString());
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    // 5. Missing georef tags -> throws
    {
        const QString p = tmpDir.filePath("nogeoref.tif");
        TIFF *tif = openSynthTiff(p, "w");
        QVERIFY(tif != nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(2));
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1));
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(32));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        float row[2] = {1.0f, 2.0f};
        TIFFWriteScanline(tif, row, 0, 0);
        TIFFWriteScanline(tif, row, 1, 0);
        TIFFClose(tif);

        GeoTIFF inspect;
        bool threw = false;
        try {
            inspect.loadImage(p.toUtf8().toStdString());
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    // 6. Out-of-bounds setValue(width, height, ...) must safely no-op
    {
        const QString p = tmpDir.filePath("oob_safe.tif");
        GeoTIFF tif;
        tif.initialize(2, 2, 0.0, 20.0, 10.0, GeoTIFF::DTDOUBLE, -9999.0);
        tif.setValue(0, 0, 1.0);
        tif.setValue(2, 0, 999.0); // x == width
        tif.setValue(0, 2, 999.0); // y == height
        tif.setValue(2, 2, 999.0); // both out of bounds
        QVERIFY(tif.saveToFile(p.toUtf8().toStdString()));

        Grid<double> loaded;
        QVERIFY(loaded.loadGridFromGeoTIFF(p));
        QCOMPARE(loaded.constValueAtIndex(0, 0), 1.0);
    }
}
