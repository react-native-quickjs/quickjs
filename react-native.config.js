module.exports = {
  dependency: {
    platforms: {
      // react-native-gpui: QuickJS as the desktop JavaScript engine, built from
      // source with the app.
      desktop: {
        cmake: 'desktop',
        jsEngine: {
          name: 'quickjs',
          register: 'rn_gpui_register_js_engine_quickjs',
          // Release bundles are compiled to QuickJS bytecode.
          bundle: './desktop/bundle.js',
          runtimeFiles: './desktop/runtime-files.js',
          // Windows: the executable re-exports these Node-API names, forwarded
          // to the engine library, so stock addons find them.
          nodeApiExports: './desktop/node-api-exports.txt',
          nodeApiLibrary: 'rnquickjs',
        },
      },
    },
  },
};
