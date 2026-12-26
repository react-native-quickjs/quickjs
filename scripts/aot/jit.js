#!/usr/bin/env node
// The AOT code of an app. The engine's compiler learns from the live program, so the
// machine code is made inside the app, by a build with "aot.mode": "profile" on
// the processor it is for, and `aot pull` saves it, one directory per target:
//
//   aot/jit/<target>/app.code         the code (JS_WriteJITCode)
//                    app.code.links   the places a linker has to fill in
//                    app.les          what trial runs found out about the code
//                    app.json         what it was made with, see saveCode
//
// A target is android-arm64-v8a, android-x86_64, ios-arm64, darwin-arm64,
// darwin-x64, linux-arm64 or linux-x64. The build turns the code of its target
// into an assembler file (the engine's jit/unit.mjs) and links it.
//
// Code fits one build of the engine and one kind of processor. Both are checked
// here, because the engine that refuses code at run time leaves an app that
// works and is slow. A function whose bytecode has changed since loses its code
// and nothing else.
//
// For the native builds (cmake/quickjs-jit.cmake, the Podfile helper):
//
//   jit.js engine-id    --project <app>                 the engine's number
//   jit.js inputs --project <app> --target <target>     files the unit is made from
//   jit.js unit   --project <app> --target <target> --out <dir>
//                                                       make it; prints its path, or
//                                                       nothing when none is wanted
//   jit.js xcode  --project <dir> --out <file>          the same inside an Xcode build,
//                                                       whose settings are in the
//                                                       environment; always writes a file
'use strict';

const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync, spawnSync } = require('node:child_process');

const PACKAGE_ROOT = path.resolve(__dirname, '..', '..');
const ENGINE = path.join(PACKAGE_ROOT, 'engine', 'quickjs-ng');
const UNIT_TOOL = path.join(ENGINE, 'jit', 'unit.mjs');
const FIT_SOURCE = path.join(PACKAGE_ROOT, 'tools', 'aot', 'codefit', 'codefit.c');
const APP_CONFIG = path.join(PACKAGE_ROOT, 'scripts', 'app-config.js');

const FILES = ['app.code', 'app.code.links'];
const MANIFEST = 'app.json';
const LESSONS = 'app.les';
const FORMAT = 1;

// What an engine that makes or uses code is built with. It decides the layout of
// the engine's structures, which the code holds, so it is part of the number.
const ENGINE_DEFINES = [
  '_GNU_SOURCE',
  'JS_ENABLE_DEBUGGER=0',
  'QJS_AOT=1',
  'QJS_JIT=1',
  'QJS_NAN_BOXING64=1',
  'QJS_REGVM=1',
];

// With what the options of the app add. Flags are not in it: they change no layout.
function engineDefines(config) {
  return [
    ...ENGINE_DEFINES,
    ...(config?.wasm?.enabled ? ['QJS_WASM=1'] : []),
    ...(config?.engine?.defines ?? []),
  ];
}

class CodeError extends Error {}

function refuse(message) {
  throw new CodeError(`react-native-quickjs: ${message}`);
}

function sha256(data) {
  return crypto.createHash('sha256').update(data).digest('hex');
}

function engineSources() {
  const own = fs
    .readdirSync(ENGINE)
    .filter(f => /^(quickjs|lib|dtoa|cutils|list|builtin-).*\.(c|h|inc)$/u.test(f))
    // The command line tools' library is not part of an app.
    .filter(f => !f.startsWith('quickjs-libc'));
  const jit = path.join(ENGINE, 'jit');
  if (!own.includes('quickjs-jit.h') || !fs.existsSync(UNIT_TOOL)) {
    refuse(`compiled code needs an engine with the JIT, and ${ENGINE} has none`);
  }
  return [...own, ...fs.readdirSync(jit).filter(f => f.endsWith('.h')).map(f => `jit/${f}`)].sort();
}

// The number of the engine build (QJS_JIT_BUILD_ID): the same for the build that
// trains and the one that ships, and for every platform, and another one after
// any change of the engine.
function engineId(config) {
  const hash = crypto.createHash('sha256');
  hash.update(engineDefines(config).join(' '));
  for (const file of engineSources()) {
    hash.update(`\n${file}\n`);
    hash.update(fs.readFileSync(path.join(ENGINE, file), 'latin1').replaceAll('\r\n', '\n'));
  }
  return hash.digest('hex').slice(0, 32);
}

function targetProcessor(target) {
  const found =
    /^(?:android-(arm64)-v8a|android-(x86_64)|(?:ios|darwin|linux)-(arm64)|(?:darwin|linux)-(x64))$/u.exec(
      target,
    );
  if (!found) refuse(`the engine has no compiler for "${target}"`);
  return found[1] || found[3] ? 'arm64' : 'x64';
}

function objectFormat(target) {
  return /^(ios|darwin)-/u.test(target) ? 'macho' : 'elf';
}

const MACHINES = new Map([
  [0x3e, 'x64'],
  [0xb7, 'arm64'],
]);

// Checks that `dir` holds a complete pair of files and says what they are.
function readCode(dir) {
  const [code, links] = FILES.map(f => path.join(dir, f));
  for (const file of [code, links]) {
    if (!fs.existsSync(file)) refuse(`${file} is missing`);
  }
  const head = fs.readFileSync(code);
  if (head.length < 88 || head.toString('latin1', 0, 8) !== 'QJSAOTI2') {
    refuse(`${code} holds no compiled code`);
  }
  const u64 = at => Number(head.readBigUInt64LE(at));
  if (u64(24) + u64(32) !== head.length) refuse(`${code} is not complete`);
  const raw = fs.readFileSync(links);
  if (raw.length < 8 || raw.length % 8 !== 0) refuse(`${links} is not complete`);
  const processor = MACHINES.get(raw.readUInt32LE(0));
  if (!processor) refuse(`${links} is for an unknown processor`);
  return {
    processor,
    size: head.length,
    pieces: head.readUInt32LE(60),
    matchers: head.readUInt32LE(80),
    sha256: sha256(head),
    linksSha256: sha256(raw),
  };
}

// Saves pulled files as the code of `target`. `from` holds them; `made` says how
// they came to be: { engine, app, trials }.
function saveCode(codePath, target, from, made) {
  const code = readCode(from);
  if (code.processor !== targetProcessor(target)) {
    refuse(`the app sent ${code.processor} code as that of ${target}`);
  }
  const dir = path.join(codePath, target);
  fs.mkdirSync(dir, { recursive: true });
  // Without its description the code is refused, so an interrupted save cannot
  // leave files of two trainings that look like one.
  fs.rmSync(path.join(dir, MANIFEST), { force: true });
  for (const file of FILES) fs.copyFileSync(path.join(from, file), path.join(dir, file));
  const manifest = { format: FORMAT, target, ...made, ...code };
  fs.writeFileSync(path.join(dir, MANIFEST), `${JSON.stringify(manifest, null, 2)}\n`);
  return manifest;
}

function readManifest(dir) {
  try {
    return JSON.parse(fs.readFileSync(path.join(dir, MANIFEST), 'utf8'));
  } catch {
    return null;
  }
}

const HOW_TO_TRAIN =
  'Set "aot.mode" to "profile", build and run a release build there, use the app, then run: ' +
  'npx react-native-quickjs aot pull';

function savedTargets(codePath) {
  if (!fs.existsSync(codePath)) return [];
  return fs.readdirSync(codePath).filter(d => fs.existsSync(path.join(codePath, d, FILES[0])));
}

// The saved code of `target`, or an error that says why this build cannot use it.
function checkCode(codePath, target, engine = engineId()) {
  const processor = targetProcessor(target);
  const dir = path.join(codePath, target);
  if (!fs.existsSync(path.join(dir, FILES[0]))) {
    const others = savedTargets(codePath);
    const android = target.startsWith('android-');
    refuse(
      `"aot.mode" is "compile" but there is no code for ${target} in ${codePath}` +
        `${others.length ? ` (only for ${others.join(', ')})` : ''}.\n${HOW_TO_TRAIN}` +
        (android
          ? `\nOr leave this ABI to the interpreter: list the others in "aot.abis".`
          : ''),
    );
  }
  const code = readCode(dir);
  if (code.processor !== processor) {
    refuse(`${dir} holds ${code.processor} code, and ${target} needs ${processor}`);
  }
  const manifest = readManifest(dir);
  if (!manifest || manifest.format !== FORMAT) {
    refuse(`${path.join(dir, MANIFEST)} is missing or of another version. Save the code with: npx react-native-quickjs aot pull`);
  }
  if (manifest.target !== target) refuse(`${dir} holds the code of ${manifest.target}`);
  if (manifest.sha256 !== code.sha256 || manifest.linksSha256 !== code.linksSha256) {
    refuse(`the files in ${dir} are not from one training. Pull the code again.`);
  }
  if (manifest.engine !== engine) {
    refuse(
      `the code for ${target} was made with another version of the engine or other options of it ` +
        `(${manifest.engine}, this is ${engine}), and code fits only its own.\n${HOW_TO_TRAIN}`,
    );
  }
  return { dir, ...manifest };
}

function kilobytes(bytes) {
  return `${Math.round(bytes / 1024).toLocaleString('en-US')} KB`;
}

function describeCode(code) {
  return (
    `${code.pieces} compiled parts, ${code.matchers} regular expressions, ${kilobytes(code.size)}` +
    `${code.trials ? `, refined by ${code.trials} trial run${code.trials === 1 ? '' : 's'}` : ''}`
  );
}

// Whether the app wants compiled code on `target`.
function isWanted(aot, target) {
  return !target.startsWith('android-') || aot.abis.includes(target.slice('android-'.length));
}

// Makes `<out>/aot_unit.S` from the saved code. Does nothing when it is there and
// made from the same, so that the native build does not assemble it again.
// Returns { unit, changed, code }, or { unit: null } when none is wanted.
function generateUnit({ config, target, out, log = console.log }) {
  const { aot } = config;
  if (!isWanted(aot, target)) {
    log(`no compiled code for ${target} ("aot.abis"); it runs in the interpreter`);
    return { unit: null, changed: false };
  }
  const engine = engineId(config);
  const code = checkCode(aot.codePath, target, engine);
  const unit = path.join(out, 'aot_unit.S');
  const stamp = path.join(out, 'aot_unit.key');
  const key = sha256(JSON.stringify([engine, target, code.sha256, code.linksSha256]));
  if (fs.existsSync(unit) && fs.existsSync(stamp) && fs.readFileSync(stamp, 'utf8') === key) {
    log(`AOT unit for ${target} is up to date (${describeCode(code)})`);
    return { unit, changed: false, code };
  }
  fs.mkdirSync(out, { recursive: true });
  fs.rmSync(stamp, { force: true });
  const run = spawnSync(
    process.execPath,
    [UNIT_TOOL, path.join(code.dir, FILES[0]), '--out', out, '--name', 'aot_unit', '--format', objectFormat(target)],
    { encoding: 'utf8' },
  );
  if (run.status !== 0 || !fs.existsSync(unit)) {
    refuse(`making the AOT unit failed:\n${run.stderr}`);
  }
  fs.writeFileSync(stamp, key);
  log(`AOT unit for ${target}: ${describeCode(code)}`);
  return { unit, changed: true, code };
}

// A clang for programs of this machine.
function findCompiler() {
  for (const cc of [process.env.RNQJS_HOST_CC, process.env.CC, 'clang', 'clang-22', 'clang-21', 'clang-20', 'clang-19'].filter(Boolean)) {
    const run = spawnSync(cc, ['--version'], { encoding: 'utf8' });
    if (run.status === 0 && /clang/u.test(run.stdout)) return cc;
  }
  return null;
}

// The program that compares code with a bundle, built for this machine on first
// use and when the engine changes; null without a clang to build it.
function fitTool(config, log) {
  const cacheDir = path.join(config.aot.cacheDir, 'tools');
  if (process.platform === 'win32') return null;
  const key = sha256(engineId(config) + sha256(fs.readFileSync(FIT_SOURCE))).slice(0, 16);
  const exe = path.join(cacheDir, `codefit-${key}`);
  if (fs.existsSync(exe)) return exe;
  const cc = findCompiler();
  if (!cc) return null;
  fs.mkdirSync(cacheDir, { recursive: true });
  log('building the tool that compares code with a bundle (once per engine version)');
  const sources = fs
    .readdirSync(ENGINE)
    .filter(f => /^(quickjs-jit-.*|libregexp|libunicode|dtoa)\.c$/u.test(f))
    .map(f => path.join(ENGINE, f));
  const temporary = `${exe}.tmp`;
  execFileSync(
    cc,
    ['-O0', '-std=gnu11', '-w', `-I${ENGINE}`, ...ENGINE_DEFINES.map(d => `-D${d}`), ...config.engine.defines.map(d => `-D${d}`),
      FIT_SOURCE, ...sources, '-o', temporary, '-lm', '-lpthread',
      ...(process.platform === 'linux' ? ['-ldl'] : [])],
    { stdio: ['ignore', 'ignore', 'inherit'] },
  );
  fs.renameSync(temporary, exe);
  return exe;
}

// How much of the saved code belongs to functions of the bundle `bytecode`:
// { functions, fit, bytes, fitBytes, other }, or null when it cannot be told.
function fitOf({ config, codeFile, bytecode, log }) {
  const tool = fitTool(config, log);
  if (!tool) return null;
  const run = spawnSync(tool, [codeFile, bytecode], { encoding: 'utf8' });
  const found = /^functions (\d+) fit (\d+) bytes (\d+) fit (\d+) other (\d+)$/mu.exec(run.stdout ?? '');
  if (!found) {
    log(`warning: the code cannot be compared with the bundle: ${(run.stderr ?? '').trim()}`);
    return null;
  }
  const [functions, fit, bytes, fitBytes, other] = found.slice(1).map(Number);
  return { functions, fit, bytes, fitBytes, other };
}

// Compares the saved code of `targets` with the bundle the app will ship, and
// says so. Stops the build when nothing fits: the code is of another app or
// platform. Called by the bundle steps, which have the bytecode.
function reportFit({ config, targets, bytecode, log = console.log }) {
  const { aot } = config;
  if (aot.ignored.length) {
    log(`warning: ${aot.ignored.map(k => `"aot.${k}"`).join(', ')} no longer mean anything and can be removed`);
  }
  for (const target of targets) {
    if (!isWanted(aot, target)) continue;
    const code = checkCode(aot.codePath, target, engineId(config));
    const fit = fitOf({
      config,
      codeFile: path.join(code.dir, FILES[0]),
      bytecode,
      log,
    });
    if (!fit) {
      log(`AOT ${target}: ${describeCode(code)}; not compared with this bundle (needs clang)`);
      continue;
    }
    const known = fit.functions - fit.other;
    const share = fit.bytes ? Math.round((100 * fit.fitBytes) / fit.bytes) : 0;
    log(
      `AOT ${target}: ${describeCode(code)}; ${fit.fit} of ${fit.functions} functions ` +
        `(${share}% of the code) belong to this bundle` +
        `${fit.other ? `, ${fit.other} to scripts outside of it` : ''}`,
    );
    if (fit.functions > 0 && fit.fit === 0) {
      refuse(`none of the code for ${target} belongs to this bundle.\n${HOW_TO_TRAIN}`);
    }
    if (known > 0 && fit.fit / known < 0.5) {
      log(
        `warning: more than half of the functions compiled for ${target} have changed and will be ` +
          'interpreted. Train again ("aot.mode": "profile", then aot pull).',
      );
    }
  }
}

function readConfig(project) {
  return JSON.parse(execFileSync(process.execPath, [APP_CONFIG, project], { encoding: 'utf8' }));
}

// The unit of an Xcode build. Every build of the app target compiles the file, so
// one that uses no code gets one with nothing in it.
function generateXcodeUnit({ config, file, env = process.env, log }) {
  const { aot } = config;
  const device = env.PLATFORM_NAME === 'iphoneos';
  let text = '/* This build uses no code compiled ahead of time. */\n';
  if (env.CONFIGURATION !== 'Debug') {
    if (aot.mode === 'profile' && device) {
      refuse(
        '"aot.mode": "profile" cannot run on an iOS device, where an app cannot make machine ' +
          'code. Run this build in the simulator of a Mac with Apple silicon: its code is that of a device.',
      );
    }
    if (aot.mode === 'compile') {
      const { unit } = generateUnit({
        config,
        target: 'ios-arm64',
        out: path.join(path.dirname(file), 'quickjs-aot'),
        log,
      });
      // An Intel simulator has another processor and runs in the interpreter.
      text = `#if defined(__arm64__)\n#include "${path.relative(path.dirname(file), unit)}"\n#endif\n`;
      // Another unit under the same name has to be compiled again.
      text += `/* ${fs.readFileSync(unit.replace(/\.S$/u, '.key'), 'utf8')} */\n`;
    }
  }
  // WebAssembly modules are compiled for a debug build as well.
  if (config.wasm.enabled && config.wasm.modules.length) {
    const { generateWasmUnit } = require('./wasm.js');
    const { unit, key } = generateWasmUnit({
      config,
      target: 'ios-arm64',
      out: path.join(path.dirname(file), 'quickjs-aot'),
      log,
    });
    text += `#if defined(__arm64__)\n#include "${path.relative(path.dirname(file), unit)}"\n#endif\n/* ${key} */\n`;
  }
  fs.mkdirSync(path.dirname(file), { recursive: true });
  if (!fs.existsSync(file) || fs.readFileSync(file, 'utf8') !== text) fs.writeFileSync(file, text);
}

function main(argv) {
  const [command, ...rest] = argv;
  const option = name => {
    const at = rest.indexOf(`--${name}`);
    if (at < 0 || rest[at + 1] === undefined) throw new Error(`jit.js ${command}: --${name} is missing`);
    return rest[at + 1];
  };
  try {
    if (command === 'engine-id') {
      console.log(engineId(rest.includes('--project') ? readConfig(option('project')) : undefined));
    } else if (command === 'inputs') {
      const dir = path.join(readConfig(option('project')).aot.codePath, option('target'));
      console.log([...FILES, MANIFEST].map(f => path.join(dir, f)).join('\n'));
    } else if (command === 'unit') {
      const { unit } = generateUnit({
        config: readConfig(option('project')),
        target: option('target'),
        out: path.resolve(option('out')),
        log: line => console.error(line),
      });
      console.log(unit ?? '');
    } else if (command === 'xcode') {
      generateXcodeUnit({
        config: readConfig(option('project')),
        file: path.resolve(option('out')),
        log: line => console.log(line),
      });
    } else {
      throw new Error('usage: jit.js engine-id | inputs | unit | xcode');
    }
    return 0;
  } catch (error) {
    console.error(error.message);
    return 1;
  }
}

if (require.main === module) process.exit(main(process.argv.slice(2)));

module.exports = {
  CodeError, ENGINE, ENGINE_DEFINES, FILES, LESSONS, checkCode, describeCode, engineId, findCompiler, generateUnit, readCode, readManifest,
  generateXcodeUnit, objectFormat, readConfig, refuse, reportFit, saveCode, sha256, targetProcessor,
};
