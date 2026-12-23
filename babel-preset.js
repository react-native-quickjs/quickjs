/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 *
 * React Native's Babel preset, without the rewrites QuickJS does not need.
 * Name it in babel.config.js in place of module:@react-native/babel-preset:
 *
 *   presets: ['module:@react-native-quickjs/quickjs/babel-preset']
 *
 * It takes the React Native preset's own options and one of its own:
 *
 *   lowerBlockScoping  rewrite let and const to var (default true: the
 *                      compiled bytecode is smaller that way)
 *
 * Private class members, async functions, destructuring, Unicode regular
 * expressions and named capture groups reach the engine as written. A
 * transform the installed React Native preset cannot turn off stays on.
 */

'use strict';

const path = require('path');

const PRESET = '@react-native/babel-preset';

// Plugins the preset lists unconditionally, so they are removed from its output.
const UNNEEDED = [
  '@babel/plugin-transform-unicode-regex',
  '@babel/plugin-transform-named-capturing-groups-regex',
];

function tryRequire(name, paths) {
  try {
    return require(require.resolve(name, { paths }));
  } catch (error) {
    if (error.code !== 'MODULE_NOT_FOUND') {
      throw error;
    }
    return null;
  }
}

/** The React Native preset the app has installed, and the directory its plugins resolve from. */
function reactNativePreset(dirname) {
  const paths = [dirname, process.cwd(), __dirname].filter(Boolean);
  const manifest = require.resolve(`${PRESET}/package.json`, { paths });
  const directory = path.dirname(manifest);
  return { preset: require(directory), directory };
}

function without(config, unneeded) {
  const kept = plugins =>
    plugins.filter(entry => !unneeded.has(Array.isArray(entry) ? entry[0] : entry));
  const result = { ...config };
  if (result.plugins) {
    result.plugins = kept(result.plugins);
  }
  if (result.overrides) {
    result.overrides = result.overrides.map(override => without(override, unneeded));
  }
  return result;
}

module.exports = function quickjsBabelPreset(api, options = {}, dirname) {
  const { preset, directory } = reactNativePreset(dirname);
  const { lowerBlockScoping = true, ...presetOptions } = options || {};
  const config = preset(
    api,
    {
      unstable_transformProfile: 'hermes-stable',
      ...presetOptions,
      customTransformOptions: {
        unstable_preserveClassPrivate: true,
        unstable_preserveAsync: true,
        unstable_preserveDestructuring: true,
        unstable_preserveBlockScoping: !lowerBlockScoping,
        ...presetOptions.customTransformOptions,
      },
    },
    dirname,
  );
  const unneeded = new Set(
    UNNEEDED.map(name => tryRequire(name, [directory])).filter(Boolean),
  );
  return without(config, unneeded);
};
