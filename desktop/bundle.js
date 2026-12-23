// The QuickJS bundle hook for react-native-gpui: compiles a bundle to QuickJS
// bytecode, which the runtime recognises by its container header
// (src/bytecode/QuickJSBytecode.h) whatever the file is called.
//
// The compiler is the one the package ships for the app's VM (bin/qjsc) when
// it matches the engine's BC_VERSION for that VM. Otherwise it is
// tools/bytecode/qjsc.c, built from this package's engine sources on first use
// with the host C compiler and the app's VM ("vm" in its options), and rebuilt
// whenever the sources or the VM change: bytecode only loads into the engine
// build that wrote it.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');

const PACKAGE_ROOT = path.resolve(__dirname, '..');
const ENGINE = path.join(PACKAGE_ROOT, 'engine', 'quickjs-ng');
const ENGINE_SOURCES = ['quickjs.c', 'libregexp.c', 'libunicode.c', 'dtoa.c'];
const QJSC_SOURCE = path.join(PACKAGE_ROOT, 'tools', 'bytecode', 'qjsc.c');
const APP_CONFIG = path.join(PACKAGE_ROOT, 'scripts', 'app-config.js');

function appConfig(projectRoot) {
  const json = execFileSync(
    process.execPath,
    [APP_CONFIG, projectRoot],
    { encoding: 'utf8' },
  );
  return JSON.parse(json);
}

function findCompiler() {
  const candidates =
    process.platform === 'win32'
      ? ['clang-cl', 'clang']
      : [process.env.CC, 'clang', 'cc'].filter(Boolean);
  for (const candidate of candidates) {
    try {
      execFileSync(candidate, ['--version'], { stdio: 'ignore' });
      return candidate;
    } catch {
      // Not installed; try the next one.
    }
  }
  throw new Error(
    '@react-native-quickjs/quickjs: no C compiler (clang or cc) found to build qjsc',
  );
}

// The BC_VERSION the engine sources this package carries write for `vm`.
function engineBytecodeVersion(vm) {
  const source = fs.readFileSync(path.join(ENGINE, 'quickjs.c'), 'utf8');
  if (vm === 'register') {
    const found = /^#define BC_VERSION \(0x80 \+ (\d+)\) \/\* register bytecode \*\//m.exec(source);
    return found ? 0x80 + Number(found[1]) : undefined;
  }
  const found = /^#define BC_VERSION (\d+) \/\* stack bytecode \*\//m.exec(source);
  return found ? Number(found[1]) : undefined;
}

// The compiler the npm package ships for `vm` (bin/qjsc, built by CI: qjsc for
// the stack VM, qjsc-regvm for the register VM), when it writes the bytecode
// this engine reads.
function shippedQjsc(vm) {
  const compilers = path.join(PACKAGE_ROOT, 'bin', 'qjsc');
  const name = vm === 'register' ? 'qjsc-regvm' : 'qjsc';
  const executable = path.join(
    compilers,
    `${process.platform}-${process.arch}`,
    process.platform === 'win32' ? `${name}.exe` : name,
  );
  try {
    const manifest = JSON.parse(
      fs.readFileSync(path.join(compilers, 'manifest.json'), 'utf8'),
    );
    const built = vm === 'register' ? manifest.regvmBcVersion : manifest.bcVersion;
    if (built !== engineBytecodeVersion(vm)) return undefined;
    fs.accessSync(executable, fs.constants.X_OK);
    return executable;
  } catch {
    return undefined;
  }
}

// The shipped compiler when it fits, else one built for `vm` unless an
// up-to-date one exists. Returns its path.
function qjscFor(vm) {
  const shipped = shippedQjsc(vm);
  if (shipped) return shipped;
  const inputs = [...ENGINE_SOURCES.map(f => path.join(ENGINE, f)), QJSC_SOURCE];
  const hash = crypto.createHash('sha256');
  hash.update(vm);
  for (const file of inputs) hash.update(fs.readFileSync(file));
  for (const header of fs.readdirSync(ENGINE).filter(f => /\.(h|inc)$/u.test(f))) {
    hash.update(fs.readFileSync(path.join(ENGINE, header)));
  }
  const key = hash.digest('hex').slice(0, 16);
  const directory = path.join(__dirname, 'build', 'qjsc');
  const executable = path.join(
    directory,
    `qjsc-${vm}-${key}${process.platform === 'win32' ? '.exe' : ''}`,
  );
  if (fs.existsSync(executable)) return executable;

  fs.mkdirSync(directory, { recursive: true });
  const cc = findCompiler();
  // The engine's own definitions (desktop/CMakeLists.txt) that bear on bytecode.
  const defines = ['_GNU_SOURCE', 'JS_ENABLE_DEBUGGER=1'];
  if (vm === 'register') defines.push('QJS_REGVM=1');
  const temporary = `${executable}.tmp`;
  const args =
    cc === 'clang-cl'
      ? [
          '/O2',
          '/std:c11',
          '/experimental:c11atomics',
          `/I${ENGINE}`,
          ...defines.map(d => `/D${d}`),
          ...inputs,
          `/Fe:${temporary}`,
        ]
      : [
          '-O2',
          '-std=gnu11',
          `-I${ENGINE}`,
          ...defines.map(d => `-D${d}`),
          ...inputs,
          '-o',
          temporary,
          '-lm',
          ...(process.platform === 'linux' ? ['-lpthread', '-ldl'] : []),
        ];
  console.log(`[quickjs] building the bytecode compiler (${vm} VM)`);
  execFileSync(cc, args, { stdio: 'inherit' });
  fs.renameSync(temporary, executable);
  return executable;
}

// The source map of the release bundle at `input`, for "aot.include" and
// "aot.exclude". react-native-gpui bundles without one, so the bundle is made
// again with one, the way react-native-gpui makes it (its default entry file
// and Metro config); Metro's cache makes this quick. The map is used only if
// that bundle is the one being compiled.
function releaseSourceMap(input, appRoot, unitDir) {
  const entryFile =
    ['index.js', 'index.ts', 'index.tsx'].find(f => fs.existsSync(path.join(appRoot, f))) ??
    'index.js';
  const metroConfig = path.join(appRoot, 'desktop', 'metro.config.js');
  const bundle = path.join(unitDir, 'sourcemap', 'index.bundle');
  const map = `${bundle}.map`;
  fs.mkdirSync(path.dirname(bundle), { recursive: true });
  const args = [
    'react-native', 'bundle', '--platform', 'desktop', '--entry-file', entryFile,
    '--bundle-output', bundle, '--sourcemap-output', map, '--dev', 'false',
    '--assets-dest', path.join(path.dirname(bundle), 'assets'),
  ];
  if (fs.existsSync(metroConfig)) args.push('--config', metroConfig);
  console.log('[quickjs] bundling again with a source map, for aot.include/aot.exclude');
  execFileSync(process.platform === 'win32' ? 'npx.cmd' : 'npx', args, {
    cwd: appRoot,
    stdio: ['ignore', 'ignore', 'inherit'],
    shell: process.platform === 'win32',
  });
  const strip = text => text.replace(/\n?\/\/# sourceMappingURL=[^\n]*\n?$/u, '');
  if (strip(fs.readFileSync(bundle, 'utf8')) !== strip(fs.readFileSync(input, 'utf8'))) {
    throw new Error(
      'react-native-quickjs: aot.include/aot.exclude need the source map of the release ' +
        `bundle, and bundling ${entryFile} again did not reproduce ${input} (a custom entry ` +
        'file or bundle option?). Remove include/exclude, or bundle with the defaults.',
    );
  }
  return map;
}

module.exports = {
  bundleExtension: '.qbc',

  // The container magic, "NSBCNGS\0" (src/bytecode/QuickJSBytecode.h).
  bytecodeMagic: Buffer.from('NSBCNGS\0', 'latin1'),

  compile: ({ input, output, dev }) => {
    // The bundle is written inside the app, so its options are found from there.
    const config = appConfig(path.dirname(path.resolve(input)));
    const { vm } = config;
    const aot = dev ? 'off' : config.aot.mode;
    // Release bytecode drops the source text it would otherwise carry for
    // Function.prototype.toString; a dev build keeps it. AOT builds compile the
    // instructions the generator models (--aot-input), and the profile build
    // compiles them too, so the profile names the functions the unit binds to.
    const args = dev ? [] : ['--strip-source'];
    // The register VM's release bytecode is packed unless the app says otherwise.
    if (!dev && !config.bytecode.packed) args.push('--no-pack');
    if (aot !== 'off') args.push('--aot-input');
    if (aot === 'profile') {
      // Prints the banner; fails a CI or packaging build.
      execFileSync(process.execPath, [APP_CONFIG, config.appRoot, '--format', 'aot-profile-banner'], {
        stdio: 'inherit',
      });
    }
    execFileSync(qjscFor(vm), [...args, input, output], { stdio: 'inherit' });
    if (aot === 'compile') {
      const { generateUnit } = require('../scripts/aot/build.js');
      const { moduleRules } = require('../scripts/aot/modules.js');
      generateUnit({
        config,
        bytecode: output,
        sourceMap: moduleRules(config.aot)
          ? releaseSourceMap(input, config.appRoot, config.aot.unitDir)
          : undefined,
        projectRoot: config.appRoot,
        log: line => console.log(`[quickjs] ${line}`),
      });
    }
    return { output };
  },
};
