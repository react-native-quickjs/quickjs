#!/usr/bin/env node
/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 *
 * Compiles a Metro bundle to QuickJS bytecode, in place. Run from the Xcode
 * bundle phase and the Gradle bundle task; see README.md.
 *
 *   node scripts/bytecode/compile.js <bundle> [--abis <abi,...>]
 *
 * The compiler is that of the app's VM ("vm" in its options). --abis names the
 * Android ABIs of the build, whose code compiled ahead of time is compared with
 * the bundle.
 *
 * Bytecode is only loadable by the engine build that produced it, so the
 * compiler is pinned to the engine by BC_VERSION. A mismatch stops the build:
 * shipping a bundle this engine cannot read fails at launch, on a user's
 * device, with nothing to point at.
 *
 * Missing compiler for the host is not an error. The bundle is left as
 * JavaScript, which runs -- just without the startup that bytecode buys.
 */

'use strict';

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');

const ROOT = path.join(__dirname, '..', '..');
const COMPILERS = path.join(ROOT, 'bin', 'qjsc');

/** The BC_VERSION the shipped engine sources define for `vm`. */
function engineBytecodeVersion(vm) {
  const engine = fs.readFileSync(path.join(ROOT, 'engine', 'quickjs-ng', 'quickjs.c'), 'utf8');
  if (vm === 'register') {
    const register = /^#define BC_VERSION \(0x80 \+ (\d+)\) \/\* register bytecode \*\//m.exec(engine);
    if (!register) throw new Error('no register BC_VERSION in engine/quickjs-ng/quickjs.c');
    return 0x80 + Number(register[1]);
  }
  const found = /^#define BC_VERSION (\d+) \/\* stack bytecode \*\//m.exec(engine);
  if (!found) throw new Error('no stack BC_VERSION in engine/quickjs-ng/quickjs.c');
  return Number(found[1]);
}

/** e.g. darwin-arm64. Matches the directory names the CI workflow writes. */
function hostPlatform() {
  return `${process.platform}-${process.arch}`;
}

function compilerPath(vm) {
  const name = vm === 'register' ? 'qjsc-regvm' : 'qjsc';
  return path.join(COMPILERS, hostPlatform(), process.platform === 'win32' ? `${name}.exe` : name);
}

/** The options of the app: Xcode writes the bundle outside of it and names its project. */
function appConfig(bundle) {
  const script = path.join(ROOT, 'scripts', 'app-config.js');
  const start = process.env.SRCROOT || path.dirname(path.resolve(bundle));
  return JSON.parse(execFileSync(process.execPath, [script, start], { encoding: 'utf8' }));
}

function skip(reason) {
  console.log(`[quickjs] ${reason}; leaving the bundle as JavaScript.`);
  process.exit(0);
}

function main(bundle, abis) {
  if (!bundle) {
    console.error('usage: compile.js <bundle>');
    process.exit(2);
  }
  if (!fs.existsSync(bundle)) skip(`${bundle} does not exist`);

  const config = appConfig(bundle);
  const { vm, aot } = config;
  const trained = aot.mode !== 'off';
  if (trained && aot.mode === 'profile') {
    /* Prints the banner; fails a CI or packaging build. */
    execFileSync(
      process.execPath,
      [path.join(ROOT, 'scripts', 'app-config.js'), config.appRoot, '--format', 'aot-profile-banner'],
      { stdio: 'inherit' }
    );
  }
  const compiler = compilerPath(vm);
  if (!fs.existsSync(compiler)) {
    if (trained) {
      /* Code belongs to bytecode: the source would be compiled on the device, into other functions. */
      console.error(`\n[quickjs] "aot.mode" is "${aot.mode}" and there is no bytecode compiler for ${hostPlatform()}.\n`);
      process.exit(1);
    }
    skip(`no bytecode compiler for ${hostPlatform()}`);
  }

  // Zipped artifacts lose the executable bit, so a compiler can arrive in the
  // repository unrunnable. Restoring it here is cheaper than the EACCES this
  // would otherwise become.
  try {
    fs.accessSync(compiler, fs.constants.X_OK);
  } catch {
    fs.chmodSync(compiler, 0o755);
  }

  const manifestPath = path.join(COMPILERS, 'manifest.json');
  const manifest = fs.existsSync(manifestPath)
    ? JSON.parse(fs.readFileSync(manifestPath, 'utf8'))
    : {};
  const engineVersion = engineBytecodeVersion(vm);
  const compilerVersion = vm === 'register' ? manifest.regvmBcVersion : manifest.bcVersion;

  if (compilerVersion !== engineVersion) {
    console.error(
      `\n[quickjs] the bytecode compiler is stale.\n` +
        `  compiler built for BC_VERSION ${compilerVersion}\n` +
        `  engine expects BC_VERSION    ${engineVersion}\n\n` +
        `Bytecode from this compiler would not load. Rebuild the compilers\n` +
        `(the "bytecode compilers" workflow) or unset RNQJS_BYTECODE.\n`
    );
    process.exit(1);
  }

  const compiled = `${bundle}.qbc`;
  const args = process.env.RNQJS_BYTECODE_KEEP_SOURCE ? [] : ['--strip-source'];
  if (vm === 'register' && !config.bytecode.packed) args.push('--no-pack');
  execFileSync(compiler, [...args, bundle, compiled], { stdio: 'inherit' });
  fs.renameSync(compiled, bundle);

  const size = fs.statSync(bundle).size;
  console.log(`[quickjs] compiled ${path.basename(bundle)} to bytecode (${size} bytes)`);

  /* PLATFORM_NAME is set by Xcode. */
  const targets = abis
    ? abis.split(',').filter(a => aot.abis.includes(a)).map(a => `android-${a}`)
    : /^iphone/.test(process.env.PLATFORM_NAME ?? '')
      ? ['ios-arm64']
      : [];
  if (trained && aot.mode === 'compile' && targets.length) {
    const { reportFit } = require('../aot/jit.js');
    try {
      reportFit({
        config,
        targets,
        bytecode: bundle,
        log: line => console.log(`[quickjs] ${line}`),
      });
    } catch (error) {
      console.error(`\n[quickjs] ${error.message}\n`);
      process.exit(1);
    }
  }
}

const abisAt = process.argv.indexOf('--abis');
main(process.argv[2], abisAt > 0 ? process.argv[abisAt + 1] : undefined);
