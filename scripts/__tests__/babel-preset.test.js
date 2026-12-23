// node --test scripts/__tests__/babel-preset.test.js
'use strict';

const assert = require('node:assert/strict');
const Module = require('node:module');
const path = require('node:path');
const { test } = require('node:test');

const ROOT = path.resolve(__dirname, '..', '..');
const preset = path.join(ROOT, 'babel-preset.js');
const presetDir = path.dirname(
  require.resolve('@react-native/babel-preset/package.json', { paths: [ROOT] }),
);
const babel = require(require.resolve('@babel/core', { paths: [presetDir] }));

const SOURCE = `
class Counter {
  #count = 0;
  #step() { return ++this.#count; }
  has(other) { return #count in other; }
  async run({a, ...rest}, [b]) {
    const value = await this.#step();
    let pattern = /(?<year>\\d{4})\\u{1F600}/u;
    return [value, a, rest, b, pattern];
  }
}
export default Counter;
`;

function transform(options) {
  return babel.transformSync(SOURCE, {
    babelrc: false,
    configFile: false,
    cwd: ROOT,
    filename: path.join(ROOT, 'input.js'),
    presets: [[preset, options]],
    caller: { name: 'metro', bundler: 'metro', platform: 'ios' },
  }).code;
}

test('what the engine runs natively is left as written', () => {
  const code = transform({});
  assert.match(code, /#count/u);
  assert.match(code, /#step\(\)/u);
  assert.match(code, /#count in /u);
  assert.match(code, /async run\(/u);
  assert.match(code, /await /u);
  assert.match(code, /\{\s*a,\s*\.\.\.rest\s*\}/u);
  assert.match(code, /\(\?<year>/u);
  assert.match(code, /\/u[;,]/u);
});

test('let and const become var unless the option keeps them', () => {
  assert.doesNotMatch(transform({}), /\b(let|const) /u);
  assert.match(transform({ lowerBlockScoping: false }), /\bconst value/u);
});

test('the React Native preset options pass through', () => {
  assert.match(transform({}), /exports/u);
  assert.match(transform({ disableImportExportTransform: true }), /export default/u);
  const lowered = transform({
    customTransformOptions: { unstable_preserveAsync: false },
  });
  assert.doesNotMatch(lowered, /async run\(/u);
  assert.match(lowered, /#count/u);
});

test('a rewrite whose plugin cannot be found stays on', () => {
  const resolve = Module._resolveFilename;
  Module._resolveFilename = function (name, parent, isMain, options) {
    // Only the preset's own lookup passes paths; React Native's preset still loads the plugin.
    if (options?.paths && name.endsWith('named-capturing-groups-regex')) {
      throw Object.assign(new Error(`Cannot find module '${name}'`), { code: 'MODULE_NOT_FOUND' });
    }
    return resolve.apply(this, arguments);
  };
  try {
    const code = transform({ compact: true });
    assert.doesNotMatch(code, /\(\?<year>/u);
    assert.match(code, /#count/u);
  } finally {
    Module._resolveFilename = resolve;
  }
});
