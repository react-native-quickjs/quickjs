const fs = require('node:fs');
const path = require('node:path');

const LIBRARY_NAMES = {
  darwin: 'librnquickjs.dylib',
  linux: 'librnquickjs.so',
  win32: 'rnquickjs.dll',
};

// The engine library is built from source with the app; its CMake copies it
// here (see CMakeLists.txt), one folder per build type.
module.exports = (platform, arch, { release = true } = {}) => {
  const library = LIBRARY_NAMES[platform];
  if (!library) return [];
  const candidate = path.join(
    __dirname,
    'build',
    'lib',
    release ? 'release' : 'debug',
    library,
  );
  return fs.existsSync(candidate) ? [candidate] : [];
};
