// node --test scripts/aot/__tests__
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawn, spawnSync } = require('node:child_process');
const { test } = require('node:test');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const APP_CONFIG = path.join(ROOT, 'scripts', 'app-config.js');
const JIT = path.join(ROOT, 'scripts', 'aot', 'jit.js');
const CLI = path.join(ROOT, 'bin', 'react-native-quickjs.js');
const jit = require(JIT);

// Without the engine sources there is no number to compare code with.
const hasEngine = fs.existsSync(path.join(ROOT, 'engine', 'quickjs-ng', 'jit', 'unit.mjs'));
const needsEngine = { skip: hasEngine ? false : 'the engine has no JIT' };

const REGISTER = { vm: 'register' };
const HOST = `${process.platform}-${process.arch}`;

function temporary() {
  return fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-jit-'));
}

function app(options) {
  const dir = temporary();
  fs.writeFileSync(
    path.join(dir, 'package.json'),
    JSON.stringify({ name: 'app', 'react-native-quickjs': options }),
  );
  return dir;
}

const cleanEnv = extra => ({
  ...process.env, RNQJS_AOT: '', RNQJS_JIT: '', RNQJS_WASM: '', CI: '', RN_GPUI_PACKAGING: '', ANDROID_HOME: '',
  ANDROID_SDK_ROOT: '', ...extra,
});

function config(options, env = {}, format = 'json') {
  return spawnSync(process.execPath, [APP_CONFIG, app(options), '--format', format], {
    encoding: 'utf8',
    env: cleanEnv(env),
  });
}

function resolved(dir) {
  return JSON.parse(
    spawnSync(process.execPath, [APP_CONFIG, dir], { encoding: 'utf8', env: cleanEnv() }).stdout,
  );
}

// The files JS_WriteJITCode writes, with nothing but zeros as code.
function writeCode(dir, processor, { fill = 0, pieces = 3 } = {}) {
  const at = 16384;
  const code = Buffer.alloc(at * 2, fill);
  code.fill(0, 0, 88);
  code.write('QJSAOTI2', 'latin1');
  code.writeBigUInt64LE(BigInt(at), 24);
  code.writeBigUInt64LE(BigInt(at), 32);
  code.writeBigUInt64LE(BigInt(at), 40);
  code.writeUInt32LE(pieces, 60);
  code.writeUInt32LE(1, 80);
  const links = Buffer.alloc(16);
  links.writeUInt32LE(processor === 'arm64' ? 0xb7 : 0x3e, 0);
  links.writeUInt32LE(96, 4);
  links.writeUInt32LE(64, 8);
  links.writeUInt32LE(8, 12);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'app.code'), code);
  fs.writeFileSync(path.join(dir, 'app.code.links'), links);
}

function saved(dir, target, engine, processor = target.includes('arm64') ? 'arm64' : 'x64', shape = {}) {
  const from = temporary();
  writeCode(from, processor, shape);
  return jit.saveCode(path.join(dir, 'aot', 'jit'), target, from, { engine, app: 'app', trials: 0 });
}

test('where the code is, and for which ABIs', () => {
  const { aot, appRoot } = JSON.parse(config({ ...REGISTER, aot: { mode: 'compile' } }).stdout);
  assert.equal(aot.codePath, path.join(appRoot, 'aot', 'jit'));
  assert.deepEqual(aot.abis, ['arm64-v8a', 'x86_64']);
});

const refused = (options, env) => {
  const run = config({ ...REGISTER, ...options }, env);
  assert.equal(run.status, 1, run.stdout);
  return run.stderr;
};
const native = (options, env) => JSON.parse(config({ ...REGISTER, ...options }, env).stdout).native.split('|');

test('compiler options are validated', () => {
  assert.match(refused({ aot: { compiler: 'clang' } }), /"clang" is gone/u);
  assert.match(refused({ aot: { code: '' } }), /code must be a path/u);
  assert.match(refused({ aot: { abis: ['armeabi-v7a'] } }), /no compiler for other ABIs/u);
  assert.match(refused({ aot: { abis: [] } }), /abis must be a list/u);
  assert.match(config({ aot: { mode: 'profile' } }).stderr, /needs "vm": "register"/u);
});

test('options of the C generator are listed, not refused', () => {
  const of = aot => JSON.parse(config({ ...REGISTER, aot }).stdout).aot.ignored;
  assert.deepEqual(of({ compiler: 'jit', include: ['react'], budget: 1 }), ['include', 'budget']);
  assert.deepEqual(of({ abis: ['x86_64'] }), []);
});

test('"jit" and "wasm"', () => {
  const has = (list, ...items) => items.forEach(i => assert.ok(list.includes(i), `${i} in ${list}`));
  has(native({}), 'JIT=false', 'WASM=false', 'WASM_MODULES=false');
  has(native({ jit: true, wasm: true }), 'JIT=true', 'JIT_BASELINE=true', 'WASM=true', 'WASM_COMPILE=true', 'WASM_SIMD=true', 'WASM_GC=false', 'WASM_GUARD=true');
  has(native({ jit: { baseline: false }, wasm: { compile: false, simd: false, gc: true, guardPages: false, modules: ['a.wasm'] } }),
    'JIT=true', 'JIT_BASELINE=false', 'WASM=true', 'WASM_COMPILE=false', 'WASM_SIMD=false', 'WASM_GC=true', 'WASM_GUARD=false', 'WASM_MODULES=true');
  has(native({ jit: true, wasm: true }, { RNQJS_JIT: '0', RNQJS_WASM: '0' }), 'JIT=false', 'WASM=false');
  has(native({}, { RNQJS_JIT: '1', RNQJS_WASM: '1' }), 'JIT=true', 'WASM=true');
  assert.match(refused({}, { RNQJS_JIT: 'yes' }), /RNQJS_JIT must be 0 or 1/u);
  assert.match(config({ jit: true }).stderr, /needs "vm": "register"/u);
  assert.match(config({ wasm: true }).stderr, /needs "vm": "register"/u);
  assert.match(refused({ wasm: { modules: ['a.js'] } }), /modules must be a list/u);
  assert.match(refused({ jit: { fast: true } }), /unknown option "fast"/u);
});

test('compiled code and "debugger": true exclude each other', () => {
  assert.match(refused({ debugger: true, jit: true }), /cannot be combined with "jit"/u);
  assert.match(refused({ debugger: true, wasm: true }), /"compile": false/u);
  assert.equal(config({ ...REGISTER, debugger: true, wasm: { compile: false } }).status, 0);
});

test('"engine" passes on what the sources ask about', needsEngine, () => {
  const { engine } = JSON.parse(config({
    engine: { defines: { JS_IC_ENTRIES: 2, QJS_PACKED_ARRAYS: true, JS_RE_PREFILTER: false, QJS_ENABLE_DUMPS: false }, cflags: ['-O3'] },
  }).stdout);
  // A switch that is only asked whether it is there is left out when it is off.
  assert.deepEqual(engine, { defines: ['JS_IC_ENTRIES=2', 'JS_RE_PREFILTER=0', 'QJS_PACKED_ARRAYS=1'], cflags: ['-O3'] });
  assert.match(refused({ engine: { defines: { NO_SUCH: 1 } } }), /has no such switch\. It has .*JS_IC_ENTRIES/u);
  assert.match(refused({ engine: { defines: { QJS_JIT: true } } }), /use "jit"/u);
  assert.match(refused({ engine: { defines: { JS_IC_ENTRIES: '2 -DX' } } }), /a number or a word/u);
  assert.match(refused({ engine: { cflags: ['-O3 -g'] } }), /without spaces/u);
});

test('code belongs to the options that change the engine', needsEngine, () => {
  const id = options => jit.engineId(resolved(app({ ...REGISTER, ...options })));
  assert.equal(id({}), jit.engineId());
  assert.equal(id({ jit: true, engine: { cflags: ['-O3'] } }), id({}));
  assert.notEqual(id({ wasm: true }), id({}));
  assert.notEqual(id({ engine: { defines: { JS_IC_ENTRIES: 2 } } }), id({}));
});

test('the banner of a profile build names what it records', () => {
  const options = { ...REGISTER, aot: { mode: 'profile' } };
  const local = config(options, {}, 'aot-profile-banner');
  assert.equal(local.status, 0);
  assert.match(local.stderr, /DO NOT SHIP[^]*trains the[^]*pull the code/u);
  assert.equal(config(options, { CI: 'true' }, 'aot-profile-banner').status, 1);
});

test('targets and their processors', () => {
  assert.equal(jit.targetProcessor('android-arm64-v8a'), 'arm64');
  assert.equal(jit.targetProcessor('android-x86_64'), 'x64');
  assert.equal(jit.targetProcessor('ios-arm64'), 'arm64');
  assert.equal(jit.targetProcessor('linux-x64'), 'x64');
  for (const bad of ['android-armeabi-v7a', 'win32-x64', 'ios-x64', '../linux-x64', undefined]) {
    assert.throws(() => jit.targetProcessor(bad), jit.CodeError);
  }
});

test('code that is damaged or half there is refused', () => {
  const dir = temporary();
  assert.throws(() => jit.readCode(dir), /app\.code is missing/u);
  writeCode(dir, 'x64');
  assert.deepEqual([jit.readCode(dir).processor, jit.readCode(dir).pieces], ['x64', 3]);
  const file = path.join(dir, 'app.code');
  const whole = fs.readFileSync(file);
  fs.writeFileSync(file, whole.subarray(0, whole.length - 1));
  assert.throws(() => jit.readCode(dir), /not complete/u);
  fs.writeFileSync(file, 'something else');
  assert.throws(() => jit.readCode(dir), /holds no compiled code/u);
  fs.writeFileSync(file, whole);
  fs.rmSync(path.join(dir, 'app.code.links'));
  assert.throws(() => jit.readCode(dir), /links is missing/u);
});

test('a build says why it cannot use the saved code', () => {
  const dir = app({});
  const codePath = path.join(dir, 'aot', 'jit');
  const check = target => () => jit.checkCode(codePath, target, 'this-engine');
  assert.throws(check('linux-x64'), /there is no code for linux-x64[^]*aot pull/u);

  saved(dir, 'android-x86_64', 'this-engine', 'x64');
  assert.equal(check('android-x86_64')().pieces, 3);
  assert.throws(
    check('android-arm64-v8a'),
    /no code for android-arm64-v8a[^]*only for android-x86_64[^]*"aot\.abis"/u,
  );

  saved(dir, 'linux-x64', 'an-older-engine');
  assert.throws(check('linux-x64'), /another version of the engine or other options of it \(an-older-engine, this is this-engine\)/u);

  // Files of the other processor under this name, by hand.
  saved(dir, 'darwin-x64', 'this-engine');
  writeCode(path.join(codePath, 'darwin-x64'), 'arm64');
  assert.throws(check('darwin-x64'), /holds arm64 code, and darwin-x64 needs x64/u);

  // The code of one training with the description of another.
  saved(dir, 'darwin-x64', 'this-engine');
  writeCode(path.join(codePath, 'darwin-x64'), 'x64', { fill: 1 });
  assert.throws(check('darwin-x64'), /not from one training/u);
  fs.rmSync(path.join(codePath, 'darwin-x64', 'app.json'));
  assert.throws(check('darwin-x64'), /app\.json is missing/u);
});

test('an app that sends code of another processor is refused', () => {
  const from = temporary();
  writeCode(from, 'x64');
  assert.throws(
    () => jit.saveCode(temporary(), 'android-arm64-v8a', from, { engine: 'e' }),
    /sent x64 code as that of android-arm64-v8a/u,
  );
});

test('the engine number is stable', needsEngine, () => {
  assert.match(jit.engineId(), /^[0-9a-f]{32}$/u);
  assert.equal(jit.engineId(), jit.engineId());
  const run = spawnSync(process.execPath, [JIT, 'engine-id'], { encoding: 'utf8' });
  assert.equal(run.stdout.trim(), jit.engineId());
});

test('the unit is made once, and again when the code changes', needsEngine, () => {
  const dir = app({ ...REGISTER, aot: { mode: 'compile' } });
  const out = path.join(dir, 'build');
  const lines = [];
  const make = target => jit.generateUnit({ config: resolved(dir), target, out, log: l => lines.push(l) });
  saved(dir, 'android-arm64-v8a', jit.engineId());
  const first = make('android-arm64-v8a');
  assert.equal(first.changed, true);
  assert.match(fs.readFileSync(first.unit, 'utf8'), /\.globl qjs_jit_unit\n/u);
  assert.equal(make('android-arm64-v8a').changed, false);
  assert.match(lines.at(-1), /up to date \(3 compiled parts, 1 regular expressions, 32 KB\)/u);
  saved(dir, 'android-arm64-v8a', jit.engineId(), 'arm64', { fill: 7 });
  assert.equal(make('android-arm64-v8a').changed, true);
});

test('an ABI left out of "aot.abis" builds without code', needsEngine, () => {
  const dir = app({ ...REGISTER, aot: { mode: 'compile', abis: ['arm64-v8a'] } });
  const unit = target =>
    spawnSync(process.execPath, [JIT, 'unit', '--project', dir, '--target', target, '--out', path.join(dir, 'b')], {
      encoding: 'utf8',
      env: cleanEnv(),
    });
  const skipped = unit('android-x86_64');
  assert.equal(skipped.status, 0);
  assert.equal(skipped.stdout.trim(), '');
  assert.match(skipped.stderr, /runs in the interpreter/u);
  const missing = unit('android-arm64-v8a');
  assert.equal(missing.status, 1);
  assert.match(missing.stderr, /no code for android-arm64-v8a/u);
});

test('Xcode builds: Debug gets nothing, a device cannot train, a unit is for arm64', needsEngine, () => {
  const make = (mode, env) => {
    const dir = app({ ...REGISTER, aot: { mode } });
    saved(dir, 'ios-arm64', jit.engineId());
    const file = path.join(dir, 'ios', 'build', 'QuickJSAotUnit.S');
    jit.generateXcodeUnit({ config: resolved(dir), file, env, log: () => {} });
    return { text: fs.readFileSync(file, 'utf8'), dir: path.dirname(file) };
  };
  const release = { CONFIGURATION: 'Release', PLATFORM_NAME: 'iphoneos' };
  assert.match(make('compile', { ...release, CONFIGURATION: 'Debug' }).text, /^\/\* This build uses no code/u);
  assert.match(make('off', release).text, /uses no code/u);
  assert.throws(() => make('profile', release), /cannot run on an iOS device/u);
  assert.match(make('profile', { ...release, PLATFORM_NAME: 'iphonesimulator' }).text, /uses no code/u);
  const { text, dir } = make('compile', release);
  assert.match(text, /^#if defined\(__arm64__\)\n#include "quickjs-aot\/aot_unit\.S"\n#endif/u);
  assert.match(fs.readFileSync(path.join(dir, 'quickjs-aot', 'aot_unit.S'), 'utf8'), /\.globl _qjs_jit_unit\n/u);
});

// An app that answers `request` as src/runtime/QuickJSAotSession.cpp does.
const FAKE_APP = `
  const fs = require('node:fs');
  const [dir, stage] = process.argv.slice(2);
  let n = 0;
  setInterval(() => {
    if (!fs.existsSync(dir + '/request')) return;
    fs.rmSync(dir + '/request');
    if (stage === 'trial') fs.writeFileSync(dir + '/app.les', '00000000000000aa 1 2 30\\n00000000000000ab 0 102 1\\n');
    else for (const f of ['app.code', 'app.code.links']) fs.copyFileSync(dir + '/made/' + f, dir + '/' + f);
    fs.writeFileSync(dir + '/done', ++n + ' ok\\n');
  }, 20);
  console.log('ready');
`;

async function withApp(base, { stage, target, engine }, run) {
  const script = path.join(temporary(), 'fake.js');
  fs.writeFileSync(script, FAKE_APP);
  const dir = path.join(base, `shop-${stage}`);
  fs.mkdirSync(dir, { recursive: true });
  writeCode(path.join(dir, 'made'), jit.targetProcessor(target));
  const child = spawn(process.execPath, [script, dir, stage], { stdio: ['ignore', 'pipe', 'inherit'] });
  try {
    await new Promise(ready => child.stdout.once('data', ready));
    fs.writeFileSync(
      path.join(dir, 'session.json'),
      JSON.stringify({ app: 'shop', pid: child.pid, started: 1, kind: 'code', stage, target, engine }),
    );
    return run(dir);
  } finally {
    const over = new Promise(done => child.once('exit', done));
    child.kill();
    await over;
    fs.rmSync(path.join(dir, 'session.json'));
  }
}

const pull = (dir, args, env) =>
  spawnSync(process.execPath, [CLI, 'aot', 'pull', '--project', dir, ...args], { encoding: 'utf8', env: cleanEnv(env) });

test('pull goes from training to trial to training', needsEngine, async () => {
  const dir = app({ ...REGISTER, aot: { mode: 'profile' } });
  const base = temporary();
  const env = { RNQJS_AOT_PROFILE_DIR: base };
  const at = name => path.join(dir, 'aot', 'jit', 'linux-x64', name);
  const next = name => fs.readFileSync(path.join(base, 'next-shop', name), 'utf8');
  const session = { target: 'linux-x64', engine: jit.engineId() };

  await withApp(base, { ...session, stage: 'train' }, () => {
    const run = pull(dir, [], env);
    assert.equal(run.status, 0, run.stderr);
    assert.match(run.stdout, /saved aot\/jit\/linux-x64: 3 compiled parts/u);
    assert.match(run.stdout, /"aot\.mode" is still "profile"/u);
    assert.doesNotMatch(run.stdout, /warning/u);
  });
  assert.equal(next('stage'), 'trial\n');
  assert.equal(next('app.code'), fs.readFileSync(at('app.code'), 'utf8'));

  await withApp(base, { ...session, stage: 'trial' }, () => {
    const run = pull(dir, [], env);
    assert.equal(run.status, 0, run.stderr);
    assert.match(run.stdout, /2 notes/u);
  });
  assert.equal(next('stage'), 'train\n');
  assert.equal(next('app.les'), fs.readFileSync(at('app.les'), 'utf8'));
  // The code of before is still usable while the next training is to come.
  assert.equal(jit.checkCode(path.join(dir, 'aot', 'jit'), 'linux-x64').trials, 0);

  await withApp(base, { ...session, stage: 'train' }, () => {
    const run = pull(dir, [], env);
    assert.equal(run.status, 0, run.stderr);
    assert.match(run.stdout, /Once more, for what lay behind/u);
  });
  assert.equal(jit.checkCode(path.join(dir, 'aot', 'jit'), 'linux-x64').trials, 1);

  const status = spawnSync(process.execPath, [CLI, 'aot', 'status', '--project', dir], { encoding: 'utf8', env: cleanEnv() });
  assert.match(status.stdout, /linux-x64: 3 compiled parts.*refined by 1 trial run/u);

  await withApp(base, { ...session, stage: 'trial' }, () =>
    assert.match(pull(dir, ['--fresh'], env).stdout, /started over/u));
  assert.ok(!fs.existsSync(at('app.les')));
  assert.ok(!fs.existsSync(path.join(base, 'next-shop', 'stage')));
});

test('pull warns when the app was built with another engine', needsEngine, async () => {
  const dir = app({ ...REGISTER, aot: { mode: 'profile' } });
  const base = temporary();
  await withApp(base, { stage: 'train', target: 'linux-x64', engine: 'old' }, () => {
    const run = pull(dir, [], { RNQJS_AOT_PROFILE_DIR: base });
    assert.equal(run.status, 0);
    assert.match(run.stdout, /warning: the code for linux-x64 was made with another version of the engine or other options of it \(old/u);
  });
});

// adb for one device whose shared storage is the directory $FAKE_SDCARD.
const FAKE_ADB = `#!/bin/sh
[ "$1" = -s ] && { [ "$2" = phone1 ] || exit 1; shift 2; }
on() { echo "$1" | sed "s#/sdcard#$FAKE_SDCARD#g"; }
case "$1" in
devices) printf 'List of devices attached\\nphone1\\tdevice\\n%s' "$FAKE_MORE" ;;
shell) sh -c "$(on "$2")" ;;
push) cp "$2" "$(on "$3")" ;;
pull) cp "$(on "$2")" "$3" ;;
*) exit 1 ;;
esac
`;

test('pull --android goes through adb', { skip: needsEngine.skip || process.platform !== 'linux' }, async () => {
  const dir = app({ ...REGISTER, aot: { mode: 'profile' } });
  const tools = temporary();
  fs.writeFileSync(path.join(tools, 'adb'), FAKE_ADB, { mode: 0o755 });
  const sdcard = temporary();
  const base = path.join(sdcard, 'Android/data/com.shop/files/react-native-quickjs/aot');
  fs.mkdirSync(base, { recursive: true });
  const env = { PATH: `${tools}:${process.env.PATH}`, FAKE_SDCARD: sdcard };
  assert.match(pull(dir, ['--android'], env).stderr, /no profile build has run on the device/u);
  await withApp(base, { stage: 'train', target: 'android-arm64-v8a', engine: jit.engineId() }, () => {
    const run = pull(dir, ['--android'], env);
    assert.equal(run.status, 0, run.stderr);
    assert.match(run.stdout, /saved aot\/jit\/android-arm64-v8a/u);
    assert.equal(fs.readFileSync(path.join(base, 'next-shop', 'stage'), 'utf8'), 'trial\n');
  });
  assert.match(pull(dir, ['--android'], { ...env, FAKE_MORE: 'phone2\tdevice\n' }).stderr, /choose one with --device/u);
  assert.match(pull(dir, ['--android', '--device', 'x'], env).stderr, /no device x/u);
});

test('compile.js takes the compiler of the VM and stops a build whose code has no bytecode', needsEngine, () => {
  const script = path.join(ROOT, 'scripts', 'bytecode', 'compile.js');
  const compilers = path.join(ROOT, 'bin', 'qjsc', HOST);
  if (fs.existsSync(compilers)) return; // needs a package without compilers
  const run = options => {
    const dir = app(options);
    const bundle = path.join(dir, 'main.js');
    fs.writeFileSync(bundle, 'globalThis.a = 1');
    return spawnSync(process.execPath, [script, bundle], { encoding: 'utf8', env: cleanEnv({ SRCROOT: '' }) });
  };
  assert.equal(run({}).status, 0);
  assert.match(run({}).stdout, /leaving the bundle as JavaScript/u);
  const trained = run({ ...REGISTER, aot: { mode: 'compile' } });
  assert.equal(trained.status, 1);
  assert.match(trained.stderr, /there is no bytecode compiler/u);
});

test('the engine, its script that makes a unit and the tools ask for one format', needsEngine, () => {
  const engine = path.join(ROOT, 'engine', 'quickjs-ng');
  const marks = [JIT, path.join(engine, 'jit', 'unit.mjs'), path.join(engine, 'quickjs-jit-image.inc')].map(
    file => fs.readFileSync(file, 'utf8').match(/QJSAOTI\d+/u)[0],
  );
  assert.deepEqual(marks, [marks[0], marks[0], marks[0]]);
});
