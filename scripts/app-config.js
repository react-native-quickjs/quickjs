#!/usr/bin/env node
// Reads the app's QuickJS options, the "react-native-quickjs" key of its
// package.json, for the Android (Gradle), iOS (CocoaPods) and desktop (CMake)
// builds, so all three are configured from one place.
//
//   node app-config.js <start-dir> [--format json|lines|feature-flags-header|modules]
//
// The app's package.json is the nearest one at or above <start-dir>. Prints the
// resolved options, defaults filled in, as JSON (default) or as KEY=VALUE lines.
// Exits 1 with a message on an unknown key or a value of the wrong type, so a
// typo fails the build instead of being ignored.
//
//   "react-native-quickjs": {
//     "vm": "stack" | "register",       engine build; default "stack"
//     "debugger": "auto" | true | false, DevTools backend; "auto" = debug builds
//     "hermesCompat": true | false,      Hermes compatibility shim (mobile)
//     "featureFlags": { name: value },   React Native feature flags (desktop)
//     "runtime": {                       QuickJSRuntimeConfig defaults
//       "memoryLimit": bytes, "stackSize": bytes,
//       "gc": { "defer": bool, "idleGapMs": n, "maxDeferralMs": n,
//               "pressureBytes": n }
//     }
//   }
//
// Absent keys keep each platform's existing default; an explicit Gradle
// property or environment variable still overrides the file.
'use strict';

const fs = require('node:fs');
const path = require('node:path');

const KEY = 'react-native-quickjs';

function fail(message) {
  process.stderr.write(`[react-native-quickjs] ${message}\n`);
  process.exit(1);
}

function findManifest(start) {
  for (let dir = path.resolve(start); ; dir = path.dirname(dir)) {
    const candidate = path.join(dir, 'package.json');
    if (fs.existsSync(candidate)) return candidate;
    if (path.dirname(dir) === dir) return null;
  }
}

function checkKeys(object, allowed, where) {
  for (const key of Object.keys(object)) {
    if (!allowed.includes(key)) {
      fail(`${where}: unknown option "${key}" (known: ${allowed.join(', ')})`);
    }
  }
}

function count(value, where) {
  if (value === undefined) return undefined;
  if (!Number.isSafeInteger(value) || value < 0) {
    fail(`${where} must be a non-negative integer`);
  }
  return value;
}

function bool(value, where) {
  if (value === undefined) return undefined;
  if (typeof value !== 'boolean') fail(`${where} must be true or false`);
  return value;
}

function resolve(options, where) {
  if (typeof options !== 'object' || options === null || Array.isArray(options)) {
    fail(`${where} must be an object`);
  }
  // lazyJson is accepted and ignored: lazy JSON parsing was removed, and apps
  // that still set it keep building.
  checkKeys(
    options,
    ['vm', 'debugger', 'hermesCompat', 'runtime', 'featureFlags', 'lazyJson'],
    where,
  );

  const vm = options.vm ?? 'stack';
  if (vm !== 'stack' && vm !== 'register') {
    fail(`${where}.vm must be "stack" or "register"`);
  }
  const debuggerOption = options.debugger ?? 'auto';
  if (debuggerOption !== 'auto' && typeof debuggerOption !== 'boolean') {
    fail(`${where}.debugger must be "auto", true or false`);
  }

  const runtime = options.runtime ?? {};
  if (typeof runtime !== 'object' || runtime === null) {
    fail(`${where}.runtime must be an object`);
  }
  checkKeys(runtime, ['memoryLimit', 'stackSize', 'gc'], `${where}.runtime`);
  const gc = runtime.gc ?? {};
  checkKeys(
    gc,
    ['defer', 'idleGapMs', 'maxDeferralMs', 'pressureBytes'],
    `${where}.runtime.gc`,
  );

  const featureFlags = options.featureFlags ?? {};
  if (
    typeof featureFlags !== 'object' ||
    featureFlags === null ||
    Array.isArray(featureFlags)
  ) {
    fail(`${where}.featureFlags must be an object`);
  }
  for (const [name, value] of Object.entries(featureFlags)) {
    if (typeof value !== 'boolean' && typeof value !== 'number') {
      fail(`${where}.featureFlags.${name} must be a boolean or a number`);
    }
  }

  return {
    vm,
    featureFlags,
    debugger: debuggerOption,
    hermesCompat: bool(options.hermesCompat, `${where}.hermesCompat`),
    runtime: {
      memoryLimit: count(runtime.memoryLimit, `${where}.runtime.memoryLimit`),
      stackSize: count(runtime.stackSize, `${where}.runtime.stackSize`),
      gc: {
        defer: bool(gc.defer, `${where}.runtime.gc.defer`),
        idleGapMs: count(gc.idleGapMs, `${where}.runtime.gc.idleGapMs`),
        maxDeferralMs: count(gc.maxDeferralMs, `${where}.runtime.gc.maxDeferralMs`),
        pressureBytes: count(gc.pressureBytes, `${where}.runtime.gc.pressureBytes`),
      },
    },
  };
}

// Preprocessor definitions for the runtime defaults; QuickJSInstance applies
// whichever are present.
function runtimeDefines(config) {
  const { runtime } = config;
  const defines = {
    RNQJS_CFG_MEMORY_LIMIT: runtime.memoryLimit,
    RNQJS_CFG_STACK_SIZE: runtime.stackSize,
    RNQJS_CFG_GC_DEFER:
      runtime.gc.defer === undefined ? undefined : Number(runtime.gc.defer),
    RNQJS_CFG_GC_IDLE_GAP_MS: runtime.gc.idleGapMs,
    RNQJS_CFG_GC_MAX_DEFERRAL_MS: runtime.gc.maxDeferralMs,
    RNQJS_CFG_GC_PRESSURE_BYTES: runtime.gc.pressureBytes,
  };
  return Object.entries(defines)
    .filter(([, value]) => value !== undefined)
    .map(([name, value]) => `${name}=${value}`);
}

// The flags React Native declares, name -> C++ type, read from the provider
// interface of the React Native the app builds with.
function declaredFeatureFlags(appRoot) {
  let reactNative;
  try {
    reactNative = path.dirname(
      require.resolve('react-native/package.json', { paths: [appRoot] }),
    );
  } catch {
    fail(`react-native is not installed under ${appRoot}`);
  }
  const header = path.join(
    reactNative,
    'ReactCommon/react/featureflags/ReactNativeFeatureFlagsProvider.h',
  );
  const flags = new Map();
  const declaration = /virtual\s+(bool|double)\s+(\w+)\(\)\s*=\s*0;/gu;
  for (const [, type, name] of fs.readFileSync(header, 'utf8').matchAll(declaration)) {
    flags.set(name, type);
  }
  return flags;
}

// A C++ header defining the app's feature-flag overrides: a subclass of
// react-native-gpui's own overrides, so the flags core needs keep their values
// unless the app names them.
function featureFlagsHeader(config, appRoot, where) {
  const declared = declaredFeatureFlags(appRoot);
  const lines = [
    '// Generated from the app\'s "react-native-quickjs".featureFlags. Do not edit.',
    '#pragma once',
    '',
    '#include "GpuiJsEngine.h"',
    '',
    'namespace qjs::desktop {',
    '',
    'class AppFeatureFlagsOverrides : public rngpui::GpuiFeatureFlagsOverrides {',
    ' public:',
  ];
  for (const [name, value] of Object.entries(config.featureFlags)) {
    const type = declared.get(name);
    if (type === undefined) {
      fail(`${where}.featureFlags: React Native has no feature flag "${name}"`);
    }
    if ((type === 'bool') !== (typeof value === 'boolean')) {
      fail(`${where}.featureFlags.${name} must be a ${type === 'bool' ? 'boolean' : 'number'}`);
    }
    lines.push(`  ${type} ${name}() override {`, `    return ${value};`, '  }');
  }
  lines.push('};', '', '} // namespace qjs::desktop', '');
  return lines.join('\n');
}

// The QuickJS modules the app depends on (packages declaring
// reactNativeQuickJSModule), resolved from the app root the way Node resolves
// them, so hoisted and linked packages are found. One directory per line.
function quickjsModules(appRoot, manifestJson) {
  const names = Object.keys({
    ...(manifestJson.dependencies ?? {}),
    ...(manifestJson.optionalDependencies ?? {}),
  });
  const dirs = [];
  for (const name of names) {
    let packageJson;
    try {
      packageJson = require.resolve(`${name}/package.json`, { paths: [appRoot] });
    } catch {
      continue;
    }
    const json = JSON.parse(fs.readFileSync(packageJson, 'utf8'));
    if (json.reactNativeQuickJSModule?.install) {
      dirs.push(fs.realpathSync(path.dirname(packageJson)));
    }
  }
  return dirs.sort();
}

function main() {
  const args = process.argv.slice(2);
  const formatIndex = args.indexOf('--format');
  const format = formatIndex >= 0 ? args[formatIndex + 1] : 'json';
  const start = args.find((arg, i) => !arg.startsWith('--') && args[i - 1] !== '--format');
  if (!start) fail('usage: app-config.js <start-dir> [--format json|lines]');

  const manifest = findManifest(start);
  let options = {};
  let json = {};
  if (manifest) {
    try {
      json = JSON.parse(fs.readFileSync(manifest, 'utf8'));
    } catch (error) {
      fail(`${manifest}: ${error.message}`);
    }
    options = json[KEY] ?? {};
  }
  const where = `${manifest ?? 'package.json'} "${KEY}"`;
  const config = resolve(options, where);
  config.defines = runtimeDefines(config);

  if (format === 'json') {
    process.stdout.write(`${JSON.stringify(config)}\n`);
  } else if (format === 'lines') {
    const lines = [
      `VM=${config.vm}`,
      `DEBUGGER=${config.debugger}`,
      `HERMES_COMPAT=${config.hermesCompat ?? ''}`,
      `DEFINES=${config.defines.join(';')}`,
    ];
    process.stdout.write(`${lines.join('\n')}\n`);
  } else if (format === 'modules') {
    const appRoot = manifest ? path.dirname(manifest) : path.resolve(start);
    const dirs = quickjsModules(appRoot, json);
    process.stdout.write(dirs.length ? `${dirs.join('\n')}\n` : '');
  } else if (format === 'feature-flags-header') {
    const appRoot = manifest ? path.dirname(manifest) : path.resolve(start);
    process.stdout.write(featureFlagsHeader(config, appRoot, where));
  } else {
    fail(`unknown --format ${format}`);
  }
}

if (require.main === module) main();

module.exports = { resolve, runtimeDefines, findManifest };
