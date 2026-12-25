#!/usr/bin/env node
// The whole way of code made by the engine's compiler, on this machine:
//
//   node tests/aot-jit/run.mjs <work-dir>
//
// An app (app.cpp, this package's runtime with a bundle) is built to train and
// runs; `aot pull` saves its code; the next start tries the code and the one
// after trains again with what was missing; then the app is built to ship, with
// the code linked in through a static library and without the compiler. It must
// give the same results and must run the code, which is asked of the engine: an
// app without its code works too.
import assert from 'node:assert/strict';
import { execFileSync, spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';

const here = import.meta.dirname;
const root = path.resolve(here, '..', '..');
const work = path.resolve(process.argv[2] ?? 'build-aot-jit');
const jit = createRequire(import.meta.url)(path.join(root, 'scripts', 'aot', 'jit.js'));
const app = path.join(work, 'app');
const sessions = path.join(work, 'sessions');
const target = `${process.platform}-${process.arch}`;
const cc = process.env.CC ?? 'clang';
const cxx = process.env.CXX ?? cc.replace(/clang(?!.*clang)/u, 'clang++');
const jobs = process.env.JOBS ?? '2';
const env = { ...process.env, RNQJS_AOT_PROFILE_DIR: sessions, RNQJS_AOT: '' };

const say = text => console.log(`-- ${text}`);
const run = (file, args) => execFileSync(file, args, { encoding: 'utf8', env, stdio: ['ignore', 'pipe', 'inherit'] });
const aot = (...args) => {
  const r = spawnSync(process.execPath, [path.join(root, 'bin', 'react-native-quickjs.js'), 'aot', ...args, '--project', app], { encoding: 'utf8', env });
  console.log((r.stdout + r.stderr).replace(/^/gmu, '   '));
  assert.equal(r.status, 0, 'the command failed');
  return r.stdout;
};

function build(kind, options = []) {
  const dir = path.join(work, kind);
  run('cmake', ['-S', here, '-B', dir, '-DCMAKE_BUILD_TYPE=Release', `-DRNQJS_ENGINE_OPTIONS=AOT=${kind}`,
    `-DCMAKE_C_COMPILER=${cc}`, `-DCMAKE_CXX_COMPILER=${cxx}`, `-DCMAKE_C_FLAGS=-w`, ...options]);
  run('cmake', ['--build', dir, '-j', jobs]);
  return dir;
}

function options(mode) {
  const packageJson = { name: 'app', 'react-native-quickjs': { vm: 'register', aot: { mode } } };
  fs.writeFileSync(path.join(app, 'package.json'), JSON.stringify(packageJson, null, 2));
}

const bundle = path.join(app, 'main.bc');

// Starts the app, lets it run until its result is there, does `meanwhile`, and
// has it quit. Returns all it printed.
async function start(exe, meanwhile = () => {}) {
  fs.rmSync(`${bundle}.quit`, { force: true });
  const child = spawn(exe, [bundle, '--wait'], { env });
  let out = '';
  child.stdout.on('data', d => (out += d));
  child.stderr.on('data', d => (out += d));
  const over = new Promise(done => child.on('close', done));
  while (!out.includes('result ') && child.exitCode === null) await new Promise(r => setTimeout(r, 50));
  await new Promise(r => setTimeout(r, 1000));
  try {
    meanwhile();
  } finally {
    fs.writeFileSync(`${bundle}.quit`, '');
  }
  assert.equal(await over, 0, `the app failed:\n${out}`);
  return out;
}

const resultOf = out => /^result (.*)$/mu.exec(out)?.[1];

fs.mkdirSync(app, { recursive: true });
for (const old of [sessions, path.join(app, 'aot')]) fs.rmSync(old, { recursive: true, force: true });
options('profile');

say('building the app to train');
const profile = path.join(build('profile'), 'aot-jit-app');
run(path.join(work, 'profile', 'qjsc'), ['--strip-source', path.join(here, 'bundle.js'), bundle]);

say('training');
let out = await start(profile, () => assert.match(aot('pull'), /compiled parts/u));
const expected = resultOf(out);
assert.ok(expected);
assert.match(out, /ticks yes/u, 'the app went on after it wrote the code');
const first = jit.checkCode(path.join(app, 'aot', 'jit'), target);

say('trying the code');
out = await start(profile, () => assert.match(aot('pull'), /notes/u));
assert.match(out, /trying the code/u);
assert.equal(resultOf(out), expected);

say('training with what the trial found; the app is asked twice, and writes again when it closes');
out = await start(profile, () => {
  aot('pull');
  aot('pull');
});
assert.equal(resultOf(out), expected);
const last = jit.checkCode(path.join(app, 'aot', 'jit'), target);
assert.equal(last.trials, 1);
assert.ok(last.pieces >= first.pieces / 2, 'the second code is no poorer');
aot('status');

say('building the app to ship');
options('compile');
const fits = [];
jit.reportFit({
  config: JSON.parse(run(process.execPath, [path.join(root, 'scripts', 'app-config.js'), app])),
  targets: [target], bytecode: bundle, log: line => fits.push(line),
});
console.log(fits.map(l => `   ${l}`).join('\n'));
assert.match(fits.join('\n'), /\(100% of the code\)|not compared/u);
const ship = path.join(build('compile', [`-DRNQJS_APP_ROOT=${app}`]), 'aot-jit-app');
out = run(ship, [bundle]);
assert.equal(resultOf(out), expected);
assert.match(out, /^unit 1$/mu, 'the code is linked and used');

say('a second build does nothing');
const unit = path.join(work, 'compile', 'rnqjs-aot', 'aot_unit.S');
const before = fs.statSync(unit).mtimeMs;
build('compile', [`-DRNQJS_APP_ROOT=${app}`]);
assert.equal(fs.statSync(unit).mtimeMs, before);

// The engine counts what it put in place, when asked to.
const placedIn = exe => {
  const r = spawnSync(exe, [bundle], { encoding: 'utf8', env: { ...env, QJS_JIT_STATS: '1' } });
  assert.equal(r.status, 0, r.stderr);
  return { out: r.stdout, err: r.stderr, placed: Number(/jit: (\d+) pieces put in place/u.exec(r.stderr)?.[1] ?? 0) };
};
const whole = placedIn(ship);
assert.ok(whole.placed > 0, `compiled functions were used:\n${whole.err}`);

say('a changed bundle runs with the code that still fits it');
const original = fs.readFileSync(bundle);
const changed = path.join(work, 'changed.js');
fs.writeFileSync(changed, fs.readFileSync(path.join(here, 'bundle.js'), 'utf8').replace('s += a[i]', 's += a[i] + 1'));
run(path.join(work, 'profile', 'qjsc'), ['--strip-source', changed, bundle]);
const drifted = placedIn(ship);
assert.equal(Number(resultOf(drifted.out)), Number(expected) + 100 * 20000);
assert.ok(drifted.placed > 0 && drifted.placed < whole.placed, `${drifted.placed} of ${whole.placed} are left`);
fs.writeFileSync(bundle, original);

say('a trial whose code does not fit trains again');
const next = path.join(sessions, 'next-aot-jit-app');
fs.writeFileSync(path.join(next, 'app.code'), 'no code');
fs.writeFileSync(path.join(next, 'stage'), 'trial\n');
out = await start(profile);
assert.match(out, /does not fit this engine; training again/u);
assert.equal(resultOf(out), expected);

say('an engine that refuses the unit says so, and the app works');
const dir = path.join(app, 'aot', 'jit', target);
const foreign = path.join(work, 'foreign');
fs.mkdirSync(foreign, { recursive: true });
for (const f of jit.FILES) fs.copyFileSync(path.join(dir, f), path.join(foreign, f));
const code = fs.readFileSync(path.join(foreign, 'app.code'));
code[8] ^= 1; // the engine's number in the file
fs.writeFileSync(path.join(foreign, 'app.code'), code);
jit.saveCode(path.join(app, 'aot', 'jit'), target, foreign, { engine: jit.engineId(), app: 'aot-jit-app', trials: 0 });
build('compile', [`-DRNQJS_APP_ROOT=${app}`]);
const refused = spawnSync(ship, [bundle], { encoding: 'utf8', env });
assert.equal(resultOf(refused.stdout), expected);
assert.match(refused.stdout, /^unit -1$/mu);
assert.match(refused.stderr, /made for another engine build or processor/u);
say('passed');
