// node --test scripts/__tests__/bytecode-config.test.js
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { test } = require('node:test');

const APP_CONFIG = path.resolve(__dirname, '..', 'app-config.js');
const { compile } = require('../../desktop/bundle.js');

function app(t, options) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-bytecode-'));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  fs.writeFileSync(
    path.join(dir, 'package.json'),
    JSON.stringify({ name: 'app', 'react-native-quickjs': options }),
  );
  return dir;
}

function config(t, options, packed = '') {
  const run = spawnSync(process.execPath, [APP_CONFIG, app(t, options)], {
    encoding: 'utf8',
    env: { ...process.env, RNQJS_AOT: '', RNQJS_BYTECODE_PACKED: packed },
  });
  return run.status === 0 ? JSON.parse(run.stdout).bytecode.packed : run.stderr;
}

test('release bytecode is packed unless the app or the environment says otherwise', t => {
  assert.equal(config(t, {}), true);
  assert.equal(config(t, { bytecode: {} }), true);
  assert.equal(config(t, { bytecode: { packed: false } }), false);
  assert.equal(config(t, { bytecode: { packed: false } }, '1'), true);
  assert.equal(config(t, { bytecode: { packed: true } }, '0'), false);
});

test('a wrong bytecode option fails the build', t => {
  assert.match(config(t, { bytecode: { packed: 'no' } }), /packed must be true or false/u);
  assert.match(config(t, { bytecode: { pack: false } }), /unknown option "pack"/u);
  assert.match(config(t, { bytecode: false }), /bytecode must be an object/u);
  assert.match(config(t, {}, 'yes'), /RNQJS_BYTECODE_PACKED must be 0 or 1/u);
});

test('the desktop bundle is written in the configured form', t => {
  const source = Array.from(
    { length: 400 },
    (_, i) => `function f${i}(a, b) { const c = a.value + b[${i % 7}]; return c > ${i} ? c : b.length; }`,
  ).join('\n');
  const size = packed => {
    const dir = app(t, { vm: 'register', bytecode: { packed } });
    const input = path.join(dir, 'main.js');
    fs.writeFileSync(input, source);
    const { output } = compile({ input, output: path.join(dir, 'main.qbc'), dev: false });
    return fs.statSync(output).size;
  };
  assert.ok(size(true) * 2 < size(false));
});
