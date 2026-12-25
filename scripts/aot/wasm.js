#!/usr/bin/env node
// The app's WebAssembly modules ("wasm": {"modules": [...]}), compiled while the
// app is built. The engine finds the code of a module by the module's contents,
// so the app loads its .wasm files as it always does. Modules that are not named
// are compiled when they are loaded, or interpreted where that is not possible.
//
// The compiler is the engine's (jit/wasmc.c), built for this machine on first
// use, once for each processor code is made for.
//
// For the native builds (cmake/quickjs-jit.cmake):
//
//   wasm.js inputs --project <app>                            the modules
//   wasm.js unit   --project <app> --target <t> --out <dir>   makes the unit, prints its path
'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { execFileSync, spawnSync } = require('node:child_process');

const { ENGINE, ENGINE_DEFINES, engineId, findCompiler, objectFormat, readConfig, refuse, sha256, targetProcessor } =
  require('./jit.js');

// jit/jit.cmake builds the tool of the same files.
const TOOL_SOURCES = [
  'jit/wasmc.c',
  ...['parse', 'build', 'opt', 'code'].map(p => `quickjs-wasm-${p}.c`),
  ...['mem', 'ra', 'lower', 'x64', 'arm64'].map(p => `quickjs-jit-${p}.c`),
];

// The processor finds the accesses outside a memory where addresses are plenty.
function hasGuardPages(config, target) {
  return config.wasm.guardPages && !target.startsWith('ios-');
}

function wasmCompiler(config, target, log) {
  const cpu = targetProcessor(target);
  const guard = Number(hasGuardPages(config, target));
  const defines = [
    ...ENGINE_DEFINES, ...config.engine.defines, 'QJS_WASM=1', `QJS_WASM_SIMD=${Number(config.wasm.simd)}`,
    `QJS_WASM_GC=${Number(config.wasm.gc)}`,
    `QJS_WASM_GUARD=${guard}`, `QJS_JIT_TARGET_${cpu.toUpperCase()}=1`,
  ];
  const key = sha256(engineId(config) + defines.join(' ')).slice(0, 16);
  const dir = path.join(config.aot.cacheDir, 'tools');
  const exe = path.join(dir, `wasmc-${cpu}-${key}`);
  if (fs.existsSync(exe)) return { exe, key };
  const cc = process.platform === 'win32' ? null : findCompiler();
  if (!cc) refuse('"wasm.modules" needs clang 19 or newer on the machine that builds the app');
  fs.mkdirSync(dir, { recursive: true });
  log(`building the WebAssembly compiler for ${cpu} (once per engine version)`);
  const temporary = `${exe}.tmp`;
  execFileSync(
    cc,
    ['-O2', '-std=gnu11', '-w', `-I${ENGINE}`, ...defines.map(d => `-D${d}`),
      ...TOOL_SOURCES.map(f => path.join(ENGINE, f)), '-o', temporary, '-lm', '-lpthread',
      ...(process.platform === 'linux' ? ['-ldl'] : [])],
    { stdio: ['ignore', 'ignore', 'inherit'] },
  );
  fs.renameSync(temporary, exe);
  return { exe, key };
}

// Makes `<out>/wasm_unit.S`. Does nothing when it is there and made from the same.
function generateWasmUnit({ config, target, out, log = console.log }) {
  const files = config.wasm.modulePaths;
  for (const file of files) {
    if (!fs.existsSync(file)) refuse(`"wasm.modules": ${file} does not exist`);
  }
  const tool = wasmCompiler(config, target, log);
  const unit = path.join(out, 'wasm_unit.S');
  const stamp = path.join(out, 'wasm_unit.key');
  const key = sha256([tool.key, objectFormat(target), ...files.map(f => sha256(fs.readFileSync(f)))].join(' '));
  if (fs.existsSync(unit) && fs.existsSync(stamp) && fs.readFileSync(stamp, 'utf8') === key) {
    return { unit, key, changed: false };
  }
  fs.mkdirSync(out, { recursive: true });
  fs.rmSync(stamp, { force: true });
  const run = spawnSync(
    tool.exe,
    ['--format', objectFormat(target), ...(hasGuardPages(config, target) ? ['--guard'] : []), '-o', unit, ...files],
    { encoding: 'utf8' },
  );
  if (run.status !== 0) refuse(`compiling the WebAssembly modules failed:\n${run.stderr}`);
  fs.writeFileSync(stamp, key);
  log(`${files.length} WebAssembly module${files.length === 1 ? '' : 's'} compiled for ${target}`);
  return { unit, key, changed: true };
}

function main(argv) {
  const [command, ...rest] = argv;
  const option = name => {
    const at = rest.indexOf(`--${name}`);
    if (at < 0 || rest[at + 1] === undefined) throw new Error(`wasm.js ${command}: --${name} is missing`);
    return rest[at + 1];
  };
  try {
    if (command !== 'inputs' && command !== 'unit') throw new Error('usage: wasm.js inputs | unit');
    const config = readConfig(option('project'));
    if (command === 'inputs') {
      console.log(config.wasm.modulePaths.join('\n'));
    } else {
      const out = path.resolve(option('out'));
      console.log(generateWasmUnit({ config, target: option('target'), out, log: line => console.error(line) }).unit);
    }
    return 0;
  } catch (error) {
    console.error(error.message);
    return 1;
  }
}

if (require.main === module) process.exit(main(process.argv.slice(2)));

module.exports = { generateWasmUnit };
