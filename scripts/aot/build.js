// Builds an app's AOT unit: the C the register VM binds to the app's bytecode
// by function digest (tools/aot/rn-integration.md). Used by every platform's
// release build in "aot": {"mode": "compile"}; the platform compiles and links
// the unit into the engine.
//
//   generateUnit({ config, bytecode, sourceMap, projectRoot, log })
//
// `bytecode` is the bundle compiled by qjsc --aot-input: the file the app
// ships, which the profile and the generator must both have seen. `sourceMap`
// is the source map of the JavaScript it was compiled from, needed only for
// "include"/"exclude".
'use strict';

const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync, spawnSync } = require('node:child_process');

const { moduleRules, selectByModule } = require('./modules.js');

const PACKAGE_ROOT = path.resolve(__dirname, '..', '..');
const ENGINE = path.join(PACKAGE_ROOT, 'engine', 'quickjs-ng');
const GENERATOR_SOURCES = path.join(PACKAGE_ROOT, 'tools', 'aot', 'qjsaot');
const ENGINE_SOURCES = ['quickjs.c', 'libregexp.c', 'libunicode.c', 'dtoa.c'];

// Definitions the generator is built with. They are the engine's definitions
// for an AOT build (desktop/CMakeLists.txt): the generator computes the
// engine's layout hash from its own build, and a unit whose hash differs from
// the engine's is refused at init.
const GENERATOR_DEFINES = ['_GNU_SOURCE', 'JS_ENABLE_DEBUGGER=0', 'QJS_REGVM=1', 'QJS_NAN_BOXING64=1', 'QJS_AOT_GEN=1'];

function hashFiles(hash, files) {
  for (const file of files) {
    hash.update(path.basename(file));
    hash.update(fs.readFileSync(file));
  }
}

function sourceFiles(dir, extensions) {
  return fs
    .readdirSync(dir)
    .filter(f => extensions.some(e => f.endsWith(e)))
    .sort()
    .map(f => path.join(dir, f));
}

// The generator, built from this package's sources on first use and whenever
// they change. Returns its path.
function generatorPath(cacheDir, log) {
  const cFiles = sourceFiles(GENERATOR_SOURCES, ['.c']);
  const inputs = [
    ...cFiles,
    ...sourceFiles(GENERATOR_SOURCES, ['.h', '.inc']),
    ...ENGINE_SOURCES.map(f => path.join(ENGINE, f)),
    ...sourceFiles(ENGINE, ['.h', '.inc']),
  ];
  const hash = crypto.createHash('sha256');
  hash.update(GENERATOR_DEFINES.join(' '));
  hashFiles(hash, inputs);
  const key = hash.digest('hex').slice(0, 16);
  const exe = path.join(cacheDir, `qjsaot-${key}${process.platform === 'win32' ? '.exe' : ''}`);
  if (fs.existsSync(exe)) return exe;

  fs.mkdirSync(cacheDir, { recursive: true });
  const cc = process.env.CC || 'clang';
  const temporary = `${exe}.tmp`;
  log(`building the AOT generator (once per engine version)`);
  execFileSync(
    cc,
    [
      '-O2',
      '-std=gnu11',
      '-w',
      `-I${ENGINE}`,
      ...GENERATOR_DEFINES.map(d => `-D${d}`),
      ...cFiles,
      ...ENGINE_SOURCES.map(f => path.join(ENGINE, f)),
      '-o',
      temporary,
      '-lm',
      ...(process.platform === 'linux' ? ['-lpthread', '-ldl'] : []),
    ],
    { stdio: 'inherit' },
  );
  fs.renameSync(temporary, exe);
  return exe;
}

function fileHash(file) {
  return crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
}

// Generates `<unitDir>/aot_unit.c` and its layout header. Skips the generator
// when nothing it reads has changed, so the C file keeps its timestamp and the
// native build does not recompile it.
function generateUnit({ config, bytecode, sourceMap, projectRoot, log = console.log }) {
  const { aot } = config;
  if (!fs.existsSync(aot.profilePath)) {
    throw new Error(
      `react-native-quickjs: "aot.mode" is "compile" but there is no profile at ` +
        `${aot.profilePath}.\nRecord one: set "aot.mode" to "profile", build and ` +
        `run a release build, use the app, then run: npx react-native-quickjs aot pull`,
    );
  }
  fs.mkdirSync(aot.unitDir, { recursive: true });
  const generator = generatorPath(path.join(aot.unitDir, 'tools'), log);
  const unit = path.join(aot.unitDir, 'aot_unit.c');
  const layout = path.join(aot.unitDir, 'aot_unit-layout.h');
  const report = path.join(aot.unitDir, 'report.txt');
  const select = path.join(aot.unitDir, 'select.txt');
  const stamp = path.join(aot.unitDir, 'key.txt');

  const rules = moduleRules(aot);
  const hash = crypto.createHash('sha256');
  hash.update(path.basename(generator));
  hash.update(fileHash(bytecode));
  hash.update(fileHash(aot.profilePath));
  hash.update(JSON.stringify([rules, aot.minCalls, aot.minLoopIterations, aot.budget]));
  const key = hash.digest('hex');
  if (fs.existsSync(unit) && fs.existsSync(stamp) && fs.readFileSync(stamp, 'utf8') === key) {
    log(`AOT unit is up to date (${path.relative(projectRoot, unit)})`);
    return { unit, changed: false };
  }

  const args = [
    '--out',
    unit,
    '--layout-header',
    layout,
    '--report',
    report,
    '--profile',
    aot.profilePath,
  ];
  args.push('--min-calls', String(aot.minCalls), '--min-loop-iters', String(aot.minLoopIterations));
  if (aot.budget !== undefined) args.push('--budget', String(aot.budget));
  if (rules) {
    if (!sourceMap) {
      throw new Error(
        'react-native-quickjs: "aot.include"/"aot.exclude" need the bundle\'s source map, ' +
          'which this build did not produce',
      );
    }
    const listed = path.join(aot.unitDir, 'functions.txt');
    execFileSync(generator, ['--list-functions', listed, bytecode], { stdio: 'inherit' });
    const { digests, byModule } = selectByModule({
      functions: fs.readFileSync(listed, 'utf8'),
      sourceMap,
      projectRoot,
      rules,
    });
    fs.writeFileSync(select, digests.map(d => `${d}\n`).join(''));
    log(
      `AOT modules: ${digests.length} functions eligible in ` +
        `${byModule.size} module${byModule.size === 1 ? '' : 's'} (include/exclude)`,
    );
    args.push('--select', select);
  }
  args.push(bytecode);
  fs.rmSync(stamp, { force: true });
  const run = spawnSync(generator, args, {
    encoding: 'utf8',
    stdio: ['ignore', 'ignore', 'pipe'],
    maxBuffer: 256 << 20,
  });
  fs.writeFileSync(path.join(aot.unitDir, 'generator.log'), run.stderr ?? '');
  if (run.status !== 0) {
    throw new Error(
      `react-native-quickjs: the AOT generator failed (exit ${run.status}); ` +
        `see ${path.join(aot.unitDir, 'generator.log')}`,
    );
  }
  // The generator's summary: what it compiled, and how much of the profile
  // still names functions of this bundle.
  const summary = run.stderr.split('\n').filter(l => /functions seen|^qjsaot: bound /u.test(l));
  for (const line of summary) log(line.replace(/^qjsaot: /u, 'AOT: '));
  // Hot functions left to the interpreter: refused by the generator, or over
  // the budget. Never silent.
  for (const line of run.stderr.split('\n').filter(l => /^qjsaot: hot function /u.test(l))) {
    log(`warning: ${line.replace(/^qjsaot: /u, '')}`);
  }
  const bound = /bound \d+\/\d+ profile records \(([\d.]+)% of profiled ops\)/u.exec(run.stderr);
  if (bound && Number(bound[1]) < 50) {
    log(
      `warning: only ${bound[1]}% of the profile's work is in this bundle; the ` +
        'profile is stale. Record a new one ("aot.mode": "profile", then aot pull).',
    );
  }
  fs.writeFileSync(stamp, key);
  return { unit, changed: true };
}

module.exports = { generateUnit, generatorPath };
