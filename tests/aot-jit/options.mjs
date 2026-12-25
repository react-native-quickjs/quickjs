#!/usr/bin/env node
// Builds the app of run.mjs with each combination of the options that decide how
// the engine is built, and checks that the program gives the same results and
// that compiled code is used where the options say so:
//
//   node tests/aot-jit/options.mjs <work-dir> [name...]
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const here = import.meta.dirname;
const root = path.resolve(here, '..', '..');
const work = path.resolve(process.argv[2] ?? 'build-options');
const cc = process.env.CC ?? 'clang';
const cxx = process.env.CXX ?? cc.replace(/clang(?!.*clang)/u, 'clang++');
const jobs = process.env.JOBS ?? '2';

// (module (func (export "fib") (param i32) (result i32) ...))
const wasm = Buffer.from(
  '0061736d010000000106016001' + '7f017f' + '03020100' + '070701036669620000' +
    '0a1e011c00200041024804' + '7f2000052000' + '41016b1000200041026b10006a0b0b', 'hex');

const variants = {
  plain: { options: {}, wasm: false },
  jit: { options: { jit: true }, wasm: false, compiles: true },
  'jit-switches': {
    options: { jit: { baseline: false }, engine: { defines: { JS_IC_ENTRIES: 2, JS_LOOP_LIMIT: 100, QJS_ENABLE_DUMPS: false }, cflags: ['-O3'] } },
    wasm: false, compiles: true,
  },
  wasm: { options: { wasm: true }, wasm: true, compiles: false },
  'wasm-interpreted': { options: { wasm: { compile: false, simd: false } }, wasm: true },
  'wasm-modules': { options: { wasm: { compile: false, modules: ['fib.wasm'] } }, wasm: true, unit: true },
  'jit-wasm': { options: { jit: true, wasm: { modules: ['fib.wasm'], guardPages: false } }, wasm: true, compiles: true, unit: true },
  debug: { options: { jit: true, wasm: true }, wasm: true, type: 'Debug' },
};

const env = { ...process.env, RNQJS_AOT: '', RNQJS_JIT: '', RNQJS_WASM: '' };
const run = (file, args) => execFileSync(file, args, { encoding: 'utf8', env, stdio: ['ignore', 'pipe', 'inherit'] });
const names = process.argv.length > 3 ? process.argv.slice(3) : Object.keys(variants);
let expected;
for (const name of names) {
  const { options, type = 'Release', ...want } = variants[name];
  const app = path.join(work, `${name}-app`);
  const dir = path.join(work, name);
  fs.mkdirSync(app, { recursive: true });
  fs.writeFileSync(path.join(app, 'package.json'), JSON.stringify({ name: 'app', 'react-native-quickjs': { vm: 'register', ...options } }));
  fs.writeFileSync(path.join(app, 'fib.wasm'), wasm);
  fs.writeFileSync(path.join(app, 'main.js'),
    `${fs.readFileSync(path.join(here, 'bundle.js'), 'utf8')}
globalThis.result += typeof WebAssembly === 'undefined' ? ' none' :
  ' ' + new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([${[...wasm]}]))).exports.fib(27);`);
  const { native } = JSON.parse(run(process.execPath, [path.join(root, 'scripts', 'app-config.js'), app]));
  run('cmake', ['-S', here, '-B', dir, `-DCMAKE_BUILD_TYPE=${type}`, `-DRNQJS_ENGINE_OPTIONS=${native}`, `-DRNQJS_APP_ROOT=${app}`,
    `-DCMAKE_C_COMPILER=${cc}`, `-DCMAKE_CXX_COMPILER=${cxx}`, '-DCMAKE_C_FLAGS=-w']);
  run('cmake', ['--build', dir, '-j', jobs]);
  const bundle = path.join(app, 'main.bc');
  run(path.join(dir, 'qjsc'), ['--strip-source', path.join(app, 'main.js'), bundle]);
  const exe = path.join(dir, 'aot-jit-app');
  const started = process.hrtime.bigint();
  const r = spawnSync(exe, [bundle], { encoding: 'utf8', env: { ...env, QJS_JIT_STATS: '1' } });
  const ms = Number(process.hrtime.bigint() - started) / 1e6;
  assert.equal(r.status, 0, `${name}: ${r.stderr}`);
  const [, js, module] = /^result (\S+) (\S+)$/mu.exec(r.stdout);
  expected ??= js;
  assert.equal(js, expected, name);
  assert.equal(module, want.wasm ? '196418' : 'none', name);
  const [baseline, compiled] = (/jit: (\d+) baseline, (\d+) optimized/u.exec(r.stderr) ?? [0, 0, 0]).slice(1).map(Number);
  if (want.compiles !== undefined) assert.equal(compiled > 0, want.compiles, `${name}: ${r.stderr}`);
  if (want.compiles) assert.equal(baseline > 0, options.jit !== undefined && options.jit.baseline !== false, `${name}: baseline code`);
  const symbols = run('nm', [exe]);
  assert.equal(/ [DdRr] qjs_wasm_unit$/mu.test(symbols), Boolean(want.unit), `${name}: the modules' unit`);
  console.log(`-- ${name}: ${ms.toFixed(0)} ms, ${baseline} functions with baseline code, ${compiled} optimized, ${Math.round(fs.statSync(exe).size / 1024)} KB`);
}
console.log('-- passed');
