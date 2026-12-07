// node --test scripts/aot/__tests__
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { test } = require('node:test');

const { allowed, compileRules, moduleRules, selectByModule } = require('../modules.js');

const APP_CONFIG = path.resolve(__dirname, '..', '..', 'app-config.js');

function app(options) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-'));
  fs.writeFileSync(
    path.join(dir, 'package.json'),
    JSON.stringify({ name: 'app', 'react-native-quickjs': options }),
  );
  return dir;
}

function config(options, env = {}, format = 'json') {
  const run = spawnSync(process.execPath, [APP_CONFIG, app(options), '--format', format], {
    encoding: 'utf8',
    env: { ...process.env, RNQJS_AOT: '', CI: '', RN_GPUI_PACKAGING: '', ...env },
  });
  return { status: run.status, stdout: run.stdout, stderr: run.stderr };
}

test('aot defaults to off and resolves its paths from the app root', () => {
  const { status, stdout } = config({ vm: 'register' });
  assert.equal(status, 0);
  const { aot, appRoot } = JSON.parse(stdout);
  assert.equal(aot.mode, 'off');
  assert.equal(aot.minCalls, 1000);
  assert.equal(aot.minLoopIterations, 1000);
  assert.equal(aot.profilePath, path.join(appRoot, 'aot', 'app.qjsprof'));
  assert.equal(
    aot.unitDir,
    path.join(appRoot, 'node_modules', '.cache', 'react-native-quickjs', 'aot'),
  );
});

test('aot modes other than off need the register VM', () => {
  const { status, stderr } = config({ aot: { mode: 'compile' } });
  assert.equal(status, 1);
  assert.match(stderr, /needs "vm": "register"/u);
});

test('aot rejects unknown keys and bad values', () => {
  assert.equal(config({ vm: 'register', aot: { mode: 'fast' } }).status, 1);
  assert.equal(config({ vm: 'register', aot: { modes: 'compile' } }).status, 1);
  assert.equal(config({ vm: 'register', aot: { include: 'react' } }).status, 1);
  assert.equal(config({ vm: 'register', aot: { hotCover: 0.95 } }).status, 1);
  assert.equal(config({ vm: 'register', aot: { minCalls: -1 } }).status, 1);
  assert.equal(config({ vm: 'register', aot: { minCalls: 0, minLoopIterations: 0 } }).status, 1);
});

test('RNQJS_AOT overrides the mode', () => {
  const { stdout } = config({ vm: 'register', aot: { mode: 'compile' } }, { RNQJS_AOT: 'off' });
  assert.equal(JSON.parse(stdout).aot.mode, 'off');
  assert.equal(config({ vm: 'register' }, { RNQJS_AOT: 'bogus' }).status, 1);
});

test('a profile build prints the banner and is refused under CI or packaging', () => {
  const options = { vm: 'register', aot: { mode: 'profile' } };
  const local = config(options, {}, 'aot-profile-banner');
  assert.equal(local.status, 0);
  assert.match(local.stderr, /AOT PROFILE BUILD -- DO NOT SHIP/u);
  assert.equal(config(options, { CI: 'true' }, 'aot-profile-banner').status, 1);
  assert.equal(config(options, { RN_GPUI_PACKAGING: '1' }, 'aot-profile-banner').status, 1);
  assert.equal(
    config(options, { CI: 'true', RNQJS_AOT_ALLOW_PROFILE: '1' }, 'aot-profile-banner').status,
    0,
  );
});

test('module rules: packages, globs, include and exclude', () => {
  assert.equal(moduleRules({}), null);
  const rules = compileRules(
    moduleRules({ include: ['react', '@scope/lib', 'src/core/**'], exclude: ['src/core/legacy/*.js'] }),
  );
  assert.ok(allowed(rules, 'node_modules/react/cjs/react.production.js'));
  assert.ok(allowed(rules, 'node_modules/a/node_modules/react/index.js'));
  assert.ok(!allowed(rules, 'node_modules/react-dom/index.js'));
  assert.ok(allowed(rules, 'node_modules/@scope/lib/x.js'));
  assert.ok(allowed(rules, 'src/core/a.ts'));
  assert.ok(allowed(rules, 'src/core/deep/b.ts'));
  assert.ok(!allowed(rules, 'src/core/legacy/old.js'));
  assert.ok(!allowed(rules, 'src/other.ts'));
  assert.ok(!allowed(rules, null));
  const excludeOnly = compileRules(moduleRules({ exclude: ['lodash'] }));
  assert.ok(allowed(excludeOnly, 'src/app.ts'));
  assert.ok(allowed(excludeOnly, null));
  assert.ok(!allowed(excludeOnly, 'node_modules/lodash/lodash.js'));
});

// A bundle of two modules on one line, as a minified bundle is: columns 0-29
// come from node_modules/react/index.js, 30 on from src/app.js.
test('functions are assigned to modules through the source map', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-map-'));
  const map = path.join(dir, 'index.bundle.map');
  // Segments [col 0, source 0, line 0, col 0] and [col 30, source 1, line 0, col 0].
  fs.writeFileSync(
    map,
    JSON.stringify({
      version: 3,
      sources: [path.join(dir, 'node_modules/react/index.js'), 'src/app.js'],
      names: [],
      mappings: 'AAAA,8BCAA',
    }),
  );
  const functions = ['aaaa 1 4 - r', 'bbbb 1 31 - a', 'cccc 1 0 - prelude'].join('\n');
  const pick = rules =>
    selectByModule({ functions, sourceMap: map, projectRoot: dir, rules: moduleRules(rules) }).digests;
  assert.deepEqual(pick({ include: ['react'] }), ['aaaa', 'cccc']);
  assert.deepEqual(pick({ include: ['src/**'] }), ['bbbb']);
  assert.deepEqual(pick({ exclude: ['react'] }), ['bbbb']);
});

test('aot pull reports a missing profile build', () => {
  const dir = app({ vm: 'register', aot: { mode: 'profile' } });
  const empty = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-none-'));
  const run = spawnSync(
    process.execPath,
    [path.resolve(__dirname, '..', '..', '..', 'bin', 'react-native-quickjs.js'), 'aot', 'pull', '--project', dir],
    { encoding: 'utf8', env: { ...process.env, RNQJS_AOT_PROFILE_DIR: empty } },
  );
  assert.equal(run.status, 1);
  assert.match(run.stderr, /no profile build has run/u);
});

