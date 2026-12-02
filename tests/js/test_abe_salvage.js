// JS API Regression Test Suite: ABE salvage logging (ActSalvage & abe-lib harvest.salvage)
Globals.include('../../js/harness.js');
Globals.include(':/abe-lib/ABE-library.js');
Test.suite('js_abe_salvage');

let __salvageCondProp = null;
let __initAge = {};

let __distCount = {};
let __distVolHa = {};
let __remAfterDistY2 = {};

let __y2 = {};
let __y3 = {};
let __y10 = {};
let __y11 = {};

const STAND_AREA = {
  1: 1.55,
  2: 1.95,
  4: 1.77,
  5: 1.27
};

let standMap = null;

function snapshotStand(id) {
  fmengine.standId = id;
  return {
    absAge: stand.absoluteAge,
    runSalvage: stand.flag('_run_salvage'),
    lastActivity: stand.lastActivity,
    trees: stand.trees.loadAll()
  };
}

function onAfterCreate() {
  standMap = new Map(Globals.path('gis/stand_grid.asc'));

  const salvageClearAct = lib.harvest.salvage({
    id: 'salvage_clear',
    salvageCondition: 'dbh > 10',
    thresholdIgnoreDamage: 10,
    thresholdReset: 0.7,
    clearAll: true
  });
  __salvageCondProp = salvageClearAct.disturbanceCondition;

  const stpSalvageClear = {
    U: [120, 120, 120],
    salvage_clear: salvageClearAct
  };

  const salvageCondAct = lib.harvest.salvage({
    id: 'salvage_cond',
    salvageCondition: 'dbh > 999',
    thresholdIgnoreDamage: 10,
    thresholdReset: 0.7,
    clearAll: true
  });

  const stpSalvageCond = {
    U: [120, 120, 120],
    salvage_cond: salvageCondAct
  };

  fmengine.addManagement(stpSalvageClear, 'stp_salvage_clear');
  fmengine.addManagementToAgentType('stp_salvage_clear', 'bgd_owner');
  fmengine.addManagement(stpSalvageCond, 'stp_salvage_cond');
  fmengine.addManagementToAgentType('stp_salvage_cond', 'bgd_owner');

  [1, 2, 4].forEach(function(id) {
    fmengine.standId = id;
    stand.setSTP('stp_salvage_clear');
    __initAge[id] = stand.absoluteAge;
  });

  fmengine.standId = 5;
  stand.setSTP('stp_salvage_cond');
  __initAge[5] = stand.absoluteAge;
}

function disturbStand(standId, filterExpr) {
  management.loadFromMap(standMap, standId, false);
  management.filter(filterExpr);
  __distCount[standId] = management.count;
  __distVolHa[standId] = management.sum('volume') / STAND_AREA[standId];
  management.disturbanceKill(0.5, 0.5, 0.5, 0.5, 'wind');
}

function manage(year) {
  if (year === 2) {
    // Stand 1: partial disturbance above thresholdIgnoreDamage (10 m3/ha), well below thresholdReset (0.7)
    disturbStand(1, 'x < 40');

    // Stand 2: severe disturbance above thresholdReset (0.7) leaving some trees to verify clearAll
    disturbStand(2, 'x < 150');
    fmengine.standId = 2;
    __remAfterDistY2[2] = stand.trees.loadAll();

    // Stand 5: severe spatial disturbance (81% empty/killed), but salvageCondition ('dbh > 999') excludes all disturbed trees
    disturbStand(5, 'x < 260');
    fmengine.standId = 5;
    __remAfterDistY2[5] = stand.trees.loadAll();
  } else if (year === 10) {
    // Stand 4: partial disturbance in decadal plan-update year (10 % 10 === 0)
    disturbStand(4, 'x > 360');
  }
}

function onYearEnd() {
  const y = Globals.year;
  if (y === 2) {
    __y2[1] = snapshotStand(1);
    __y2[2] = snapshotStand(2);
    __y2[5] = snapshotStand(5);
  } else if (y === 3) {
    __y3[1] = snapshotStand(1);
    __y3[2] = snapshotStand(2);
    __y3[5] = snapshotStand(5);
  } else if (y === 10) {
    __y10[4] = snapshotStand(4);
  } else if (y === 11) {
    __y11[4] = snapshotStand(4);
  }
}

Test.add('lib.harvest.salvage forwards salvageCondition to disturbanceCondition', function(assert) {
  assert.eq(__salvageCondProp, 'dbh > 10', 'salvageCondition forwarded as disturbanceCondition');
});

Test.add('Partial disturbance below thresholdReset does not reset or clear-cut stand (mStandGrid vs mLocalGrid)', function(assert) {
  assert.gt(__distCount[1], 0, 'Stand 1 had disturbed trees');
  assert.gt(__distVolHa[1], 10, 'Stand 1 disturbed volume/ha exceeded thresholdIgnoreDamage (10)');
  assert.gte(__y2[1].absAge, 60, 'Stand 1 absoluteAge at Y2 was not reset to 0');
  assert.neq(__y2[1].runSalvage, true, 'Stand 1 _run_salvage not triggered');
  assert.gt(__y3[1].trees, 100, 'Stand 1 was not clear-cut in Y3');
});

Test.add('Severe disturbance above thresholdReset resets stand and clearAll harvests remaining trees', function(assert) {
  assert.gt(__distCount[2], 0, 'Stand 2 had disturbed trees');
  assert.gt(__distVolHa[2], 10, 'Stand 2 disturbed volume/ha exceeded thresholdIgnoreDamage (10)');
  assert.gt(__remAfterDistY2[2], 0, 'Stand 2 retained surviving trees after Y2 disturbance');
  assert.eq(__y2[2].absAge, 0, 'Stand 2 absoluteAge at Y2 reset to 0');
  assert.eq(__y2[2].runSalvage, true, 'Stand 2 _run_salvage set at Y2');
  assert.eq(__y3[2].trees, 0, 'Stand 2 clearAll clear-cut surviving trees in Y3');
  assert.eq(__y3[2].runSalvage, false, 'Stand 2 _run_salvage cleared in Y3');
});

Test.add('Partial disturbance in decadal plan-update year (Year 10) reloads stand trees before grid check', function(assert) {
  assert.gt(__distCount[4], 0, 'Stand 4 had disturbed trees');
  assert.gt(__distVolHa[4], 10, 'Stand 4 disturbed volume/ha exceeded thresholdIgnoreDamage (10)');
  assert.gte(__y10[4].absAge, 100, 'Stand 4 absoluteAge at Y10 was not reset to 0');
  assert.neq(__y10[4].runSalvage, true, 'Stand 4 _run_salvage not triggered');
  assert.gt(__y11[4].trees, 100, 'Stand 4 was not clear-cut in Y11');
});

Test.add('salvageCondition filters disturbed trees so unmet condition prevents salvaging and reset', function(assert) {
  assert.gt(__distCount[5], 0, 'Stand 5 had disturbed trees');
  assert.gt(__distVolHa[5], 10, 'Stand 5 disturbed volume/ha exceeded thresholdIgnoreDamage (10)');
  assert.gt(__remAfterDistY2[5], 0, 'Stand 5 retained surviving trees after Y2 disturbance');
  assert.neq(__y2[5].lastActivity, 'salvage_cond', 'Stand 5 did not execute salvage_cond when condition unmet');
  assert.gte(__y2[5].absAge, 45, 'Stand 5 absoluteAge at Y2 was not reset to 0');
  assert.gt(__y3[5].trees, 0, 'Stand 5 was not clear-cut in Y3');
});

function onFinish() {
  Test.run();
}
