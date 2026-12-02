// JS API Test Suite: StandGridOut custom Map via Globals.useSpecialMapForOutputs()
Globals.include('../../js/harness.js');
Test.suite('js_standgrid_custom_map');

let customMap = null;

function onAfterCreate() {
  customMap = new Map();
  customMap.clearProjectArea();
  customMap.createStand(10, 'x >= 200 and x < 400 and y >= 0 and y < 200', false);
  Globals.useSpecialMapForOutputs(customMap);
}

Test.add('Custom Map partitions 8 ha into stand 0 (4 ha) and stand 10 (4 ha)', function(assert) {
  assert.ok(customMap !== null && customMap.valid, 'customMap is valid');
  assert.approx(customMap.area(0), 40000, 1e-6, 'stand 0 covers left 4 ha');
  assert.approx(customMap.area(10), 40000, 1e-6, 'stand 10 covers right 4 ha');
});

function onFinish() {
  Test.run();
}
