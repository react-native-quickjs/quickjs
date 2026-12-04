const path = require('path');
const { makeMetroConfig } = require('@react-native-gpui/core/metro.config');

const config = makeMetroConfig({
  projectRoot: path.resolve(__dirname, '..'),
});

// The example lives inside the engine's repository, whose build trees are far
// too large for Watchman to watch; Node's crawler only walks what Metro needs.
// Its build trees, scratch space and native sources hold nothing a bundle
// imports, so the crawler skips them.
const repoRoot = path.resolve(__dirname, '../..');
const skipped = new RegExp(
  `^${repoRoot.replace(/[/\\.]/g, '\\$&')}/(build[^/]*|\\.local|\\.git|engine|tools|tests|bin|docs|android|apple|example/(android|ios|desktop/build))/`,
);
const blockList = [config.resolver.blockList, skipped].filter(Boolean);

module.exports = {
  ...config,
  resolver: { ...config.resolver, useWatchman: false, blockList },
};
