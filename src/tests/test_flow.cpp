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

#include "test_flow.h"

#include <QtTest/QtTest>
#include <cmath>

#include "flowmodel.h"
#include "grid.h"

namespace {
constexpr double kPi = 3.14159265358979323846;

void configureStandardAvalanche(FlowModel &model)
{
    FlowParameters &p = model.parameters();
    p.alpha = 25.0f;
    p.exp = 8.0f;
    p.flux_threshold = 0.0003f;
    p.max_z_delta = 8848.0f;
    p.preview_mode = false;
    p.forest_friction_enabled = false;
    p.forest_detrainment_enabled = false;
}

// Build a 15x15 DEM where start cell (7,12) reaches (7,10) in both 2 hops
// (7,12)->(7,11)->(7,10) and 3 hops (7,12)->(6,12)->(6,11)->(7,10) so (7,10)
// is popped before the 3-hop branch arrives and gets re-pushed into cell_list.
Grid<float> makeConvergenceDem()
{
    Grid<float> dem(10.0f, 15, 15);
    dem.initialize(1050.0f);
    dem.valueAtIndex(7, 12) = 1000.0f; // Start S
    dem.valueAtIndex(7, 11) = 990.0f;  // A: z_delta = 10 - 10*tan(25) = 5.337 (popped idx=1)
    dem.valueAtIndex(6, 12) = 985.0f;  // D: z_delta = 15 - 10*tan(25) = 10.337 (popped idx=2)
    dem.valueAtIndex(6, 11) = 970.0f;  // E: z_delta = 10.337 + 15 - 4.663 = 20.674 (popped idx=4)
    dem.valueAtIndex(7, 10) = 940.0f;  // X: pushed by A (idx=3), popped at idx=3, re-pushed by E (idx=5)
    dem.valueAtIndex(7, 9)  = 983.0f;  // Y: reachable from X visit #1 (z_delta=50.674), unreachable from visit #2 (44.08)
    return dem;
}
} // namespace

void TestFlow::testDefaultsAndPreviewMode()
{
    FlowParameters defaults;
    QCOMPARE(defaults.preview_mode, false);

    Grid<float> dem(10.0f, 15, 15);
    for (int y = 0; y < 15; ++y) {
        for (int x = 0; x < 15; ++x) {
            dem.valueAtIndex(x, y) = 1000.0f + 15.0f * y; // steep south-facing plane
        }
    }
    Grid<float> fsi(dem.metricRect(), dem.cellsize());
    fsi.initialize(0.0f);

    Grid<double> starts(dem.metricRect(), dem.cellsize());
    starts.initialize(0.0);
    starts.valueAtIndex(7, 12) = 1.0;
    starts.valueAtIndex(7, 10) = 1.0;

    FlowModel model;
    QVERIFY(model.setup(&dem, fsi));
    configureStandardAvalanche(model);
    model.setStartArea(1, &starts);

    // Default preview_mode = false: both start cells run independently
    QVERIFY(model.run("avalanche"));
    QCOMPARE(model.count()(7, 12), 1);
    QCOMPARE(model.count()(7, 10), 2);
    QCOMPARE(model.count()(7, 8), 2);

    // preview_mode = true: lower start cell (7,10) is traversed by (7,12) and skipped
    model.parameters().preview_mode = true;
    QVERIFY(model.run("avalanche"));
    QCOMPARE(model.count()(7, 12), 1);
    QCOMPARE(model.count()(7, 10), 1);
    QCOMPARE(model.count()(7, 8), 1);
}

void TestFlow::testPerPathDeduplication()
{
    Grid<float> dem = makeConvergenceDem();
    Grid<float> fsi(dem.metricRect(), dem.cellsize());
    fsi.initialize(0.0f);

    // Single start cell S=(7,12) where (7,10) is pushed twice into cell_list
    FlowModel model;
    QVERIFY(model.setup(&dem, fsi));
    configureStandardAvalanche(model);
    model.setStartArea(dem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(model.run("avalanche"));

    // For 1 start cell, count <= 1 everywhere and energySum == energy everywhere
    for (int i = 0; i < model.count().count(); ++i) {
        QVERIFY(model.count()[i] <= 1);
        QVERIFY(std::abs(model.energySum()[i] - model.energy()[i]) < 1e-4f);
    }
    QCOMPARE(model.count()(7, 10), 1);
    QVERIFY(model.energy()(7, 10) > 49.0f);

    // Two start cells: (7,12) and (7,11) both reach (7,10)
    Grid<double> starts(dem.metricRect(), dem.cellsize());
    starts.initialize(0.0);
    starts.valueAtIndex(7, 12) = 1.0;
    starts.valueAtIndex(7, 11) = 1.0;
    model.setStartArea(1, &starts);
    QVERIFY(model.run("avalanche"));

    QCOMPARE(model.count()(7, 10), 2);

    // Run each start cell individually to verify exact additive sum of per-path maxima
    model.setStartArea(dem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(model.run("avalanche"));
    float e1 = model.energy()(7, 10);

    model.setStartArea(dem.cellCenterPoint(QPoint(7, 11)));
    QVERIFY(model.run("avalanche"));
    float e2 = model.energy()(7, 10);

    model.setStartArea(1, &starts);
    QVERIFY(model.run("avalanche"));
    QVERIFY(std::abs(model.energySum()(7, 10) - (e1 + e2)) < 1e-3f);
}

void TestFlow::testTravelAngles()
{
    Grid<float> dem(10.0f, 15, 15);
    for (int y = 0; y < 15; ++y) {
        for (int x = 0; x < 15; ++x) {
            dem.valueAtIndex(x, y) = 1000.0f + 15.0f * y; // slope = atan(1.5) ~= 56.31 deg
        }
    }
    Grid<float> fsi(dem.metricRect(), dem.cellsize());
    fsi.initialize(0.0f);

    FlowModel model;
    QVERIFY(model.setup(&dem, fsi));
    configureStandardAvalanche(model);
    model.setStartArea(dem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(model.run("avalanche"));

    // Untouched cell and start cell must be 0 (not stuck at 90)
    QCOMPARE(model.slTravelAngle()(0, 0), 0.0f);
    QCOMPARE(model.slTravelAngle()(7, 12), 0.0f);
    QCOMPARE(model.fpTravelAngle()(7, 12), 0.0f);

    // Downslope cells should have realistic travel angles between 0 and 90 deg
    float sl = model.slTravelAngle()(7, 10);
    float fp = model.fpTravelAngle()(7, 10);
    QVERIFY(sl > 40.0f && sl < 90.0f);
    QVERIFY(fp > 40.0f && fp < 90.0f);
    QVERIFY(fp <= sl + 1e-4f);
}

void TestFlow::testForestFrictionAndDetrainment()
{
    // 1. Start cell with FSI = 1.0 must NOT apply forest friction or detrainment
    // Keep only a narrow channel to isolate analytical steps from (7,12)->(7,11)->(7,10)
    Grid<float> channelDem(10.0f, 15, 15);
    channelDem.initialize(2000.0f);
    channelDem.valueAtIndex(7, 12) = 1000.0f; // Start
    channelDem.valueAtIndex(7, 11) = 940.0f;  // drop 60m -> z_delta = 60 - 10*tan(25) = 55.3369m (> 45.8716m, < 64.872m!)
    channelDem.valueAtIndex(7, 10) = 900.0f;  // drop 40m from (7,11)

    Grid<float> fsi(channelDem.metricRect(), channelDem.cellsize());
    fsi.initialize(0.0f);
    fsi.valueAtIndex(7, 12) = 1.0f; // Start cell forested

    FlowModel modelNoFor;
    QVERIFY(modelNoFor.setup(&channelDem, fsi));
    configureStandardAvalanche(modelNoFor);
    modelNoFor.setStartArea(channelDem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(modelNoFor.run("avalanche"));

    FlowModel modelStartFor;
    QVERIFY(modelStartFor.setup(&channelDem, fsi));
    configureStandardAvalanche(modelStartFor);
    modelStartFor.parameters().forest_friction_enabled = true;
    modelStartFor.parameters().max_added_friction_forest = 10.0f;
    modelStartFor.parameters().min_added_friction_forest = 2.0f;
    modelStartFor.parameters().no_friction_effect_v = 30.0f;
    modelStartFor.setStartArea(channelDem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(modelStartFor.run("avalanche"));

    QVERIFY(std::abs(modelStartFor.energy()(7, 11) - modelNoFor.energy()(7, 11)) < 1e-5f);

    // 2. Non-start cell (7,11) with z_delta = 55.3369m and v_thresh = 30 m/s:
    // Using 2*9.81 gives z_delta_lim = 45.8716m < 55.3369m, so only min_added_friction (2 deg) applies.
    fsi.valueAtIndex(7, 12) = 0.0f;
    fsi.valueAtIndex(7, 11) = 1.0f;
    QVERIFY(modelStartFor.setup(&channelDem, fsi));
    modelStartFor.setStartArea(channelDem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(modelStartFor.run("avalanche"));

    double z11 = 60.0 - 10.0 * std::tan(25.0 * kPi / 180.0);
    double expected_z10 = z11 + 40.0 - 10.0 * std::tan(27.0 * kPi / 180.0);
    QVERIFY(std::abs(modelStartFor.energy()(7, 10) - static_cast<float>(expected_z10)) < 1e-3f);

    // 3. Forest detrainment with no_detrainment_effect_v = 0 must not produce NaNs and must reduce flux
    FlowModel modelDetrain;
    QVERIFY(modelDetrain.setup(&channelDem, fsi));
    configureStandardAvalanche(modelDetrain);
    modelDetrain.parameters().forest_detrainment_enabled = true;
    modelDetrain.parameters().max_added_detrainment_forest = 0.2f;
    modelDetrain.parameters().min_added_detrainment_forest = 0.05f;
    modelDetrain.parameters().no_detrainment_effect_v = 0.0f;
    modelDetrain.setStartArea(channelDem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(modelDetrain.run("avalanche"));

    for (int i = 0; i < modelDetrain.flux().count(); ++i) {
        QVERIFY(std::isfinite(modelDetrain.flux()[i]));
        QVERIFY(std::isfinite(modelDetrain.energy()[i]));
    }
    // Cell (7,11) has flux = 1.0 entering, minus 0.05 detrainment = 0.95 forwarded to (7,10)
    QVERIFY(std::abs(modelDetrain.flux()(7, 10) - 0.95f) < 1e-4f);
}

void TestFlow::testCoordinateMergedBackCalc()
{
    Grid<float> dem = makeConvergenceDem();
    Grid<float> fsi(dem.metricRect(), dem.cellsize());
    fsi.initialize(0.0f);

    Grid<int> infra(dem.metricRect(), dem.cellsize());
    infra.initialize(0);
    infra.valueAtIndex(7, 9) = 2; // Y is hit only by visit #1 of X=(7,10), not visit #2 from E=(6,11)

    FlowModel model;
    QVERIFY(model.setup(&dem, fsi));
    configureStandardAvalanche(model);
    model.setInfrastructure(infra);
    model.setStartArea(dem.cellCenterPoint(QPoint(7, 12)));
    QVERIFY(model.run("avalanche"));

    // Coordinate-merged back-tracking propagates 2 back through X=(7,10) into both A=(7,11) and E=(6,11)->D=(6,12)
    QCOMPARE(model.backCalc()(7, 9), 2);
    QCOMPARE(model.backCalc()(7, 10), 2);
    QCOMPARE(model.backCalc()(7, 11), 2);
    QCOMPARE(model.backCalc()(6, 11), 2);
    QCOMPARE(model.backCalc()(6, 12), 2);
    QCOMPARE(model.backCalc()(7, 12), 2);
}
