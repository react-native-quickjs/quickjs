// `react-native-quickjs aot <command>`: the AOT workflow of an app.
//
//   aot pull     save the machine code the app's profile build made to the
//                directory in "aot.code" (default aot/jit)
//   aot status   the saved code and whether this version of the engine takes it
//
// A profile build ("aot": {"mode": "profile"}) has a session directory per app
// process (src/runtime/QuickJSAotSession.h). `pull` asks a running app to write
// and waits for it; an app that has exited wrote when it closed.
//
// Code goes through two kinds of start (src/runtime/QuickJSAotCode.h). `pull`
// after a training saves the code and has the next start try it, without the
// compiler; `pull` after such a trial saves what the code lacked and has the
// next start train again with that. The code is usable after the first training
// and better after every trial.
'use strict';

const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');

const { CodeError, FILES, LESSONS, checkCode, describeCode, engineId, readManifest, saveCode, targetProcessor } = require('./jit.js');
const { androidStores, localStore, simulatorStores } = require('./stores.js');

const APP_CONFIG = path.resolve(__dirname, '..', 'app-config.js');

function appConfig(project) {
  return JSON.parse(execFileSync(process.execPath, [APP_CONFIG, project], { encoding: 'utf8' }));
}

// Mirrors aotBaseDir() in src/runtime/QuickJSAotSession.cpp.
function desktopBaseDir() {
  if (process.env.RNQJS_AOT_PROFILE_DIR) return process.env.RNQJS_AOT_PROFILE_DIR;
  let base;
  if (process.platform === 'win32') base = process.env.LOCALAPPDATA;
  else if (process.platform === 'darwin') base = path.join(os.homedir(), 'Library', 'Caches');
  else base = process.env.XDG_CACHE_HOME || path.join(os.homedir(), '.cache');
  return path.join(base || os.tmpdir(), 'react-native-quickjs', 'aot');
}

function desktopSessions() {
  return localStore(desktopBaseDir()).sessions();
}

function describe(session) {
  const when = new Date(session.started * 1000).toLocaleString();
  return `${session.app} (pid ${session.pid}, started ${when}${session.alive ? '' : ', exited'})`;
}

function sleep(ms) {
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
}

// Asks a running app for its recording and waits until it is written. The app
// writes on its JS thread; code is compiled then, which takes seconds.
function requestDump(store, session, timeoutMs = 600000) {
  const done = `${session.id}/done`;
  store.remove(done);
  store.write(`${session.id}/request`, '');
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    sleep(100);
    const now = store.text(done) ?? '';
    if (now === '') continue;
    if (!now.includes(' ok')) {
      throw new Error(`the app could not write its recording (${now.trim()})`);
    }
    return;
  }
  throw new Error(
    `the app did not answer within ${timeoutMs / 1000}s. It writes on its JS ` +
      'thread: is it a release build in "aot.mode": "profile", and responsive?',
  );
}

// The session to pull from: { store, session }. A running app is preferred to
// one that has exited, which counts when it left `file` behind.
function chooseSession(stores, { pid, files, where }) {
  let found = stores.flatMap(store => store.sessions().map(session => ({ store, session })));
  if (pid !== undefined) found = found.filter(f => f.session.pid === pid);
  found = found.filter(f => f.session.kind === 'code');
  const alive = found.filter(f => f.session.alive);
  if (alive.length === 1) return alive[0];
  if (alive.length > 1) {
    throw new Error(
      `several profile builds are running; choose one with --pid:\n` +
        alive.map(f => `  --pid ${f.session.pid}  ${describe(f.session)}`).join('\n'),
    );
  }
  found.sort((a, b) => b.session.started - a.session.started);
  const left = found.find(f => files(f.session).every(n => f.store.text(`${f.session.id}/${n}`) !== null));
  if (left) return left;
  throw new Error(
    `no profile build has run ${where}.\n` +
      'Set "aot.mode" to "profile", build a release build, run it and use the app.',
  );
}

function record({ store, session }, what) {
  if (session.alive) {
    console.log(`asking ${describe(session)} for its ${what}`);
    requestDump(store, session);
  } else {
    console.log(`using the ${what} ${describe(session)} wrote when it closed`);
  }
}

function fetch(store, from, to) {
  if (!store.get(from, to)) throw new Error(`cannot read ${from} in ${store.describe()}`);
}

// A trial notes where code is left. What comes after such a place is seen by the next one, in code that no longer leaves there; a third finds next to nothing.
const TRIALS = 2;

function pullCode(stores, options, config) {
  const { codePath } = config.aot;
  const chosen = chooseSession(stores, {
    pid: options.pid,
    files: session => ['done', session.stage === 'trial' ? LESSONS : FILES[0]],
    where: options.where,
  });
  const { store, session } = chosen;
  const { target, stage, engine, app } = session;
  targetProcessor(target); // refuses a name that is no target
  const next = `next-${app}`;
  const dir = path.join(codePath, target);
  const shown = path.relative(config.appRoot, dir);
  const lessons = path.join(dir, LESSONS);
  // The stage is written last: an app started in between sees the old one.
  const setStage = name => store.write(`${next}/stage`, `${name}\n`);

  if (options.fresh) {
    fs.rmSync(lessons, { force: true });
    for (const file of [LESSONS, 'stage', FILES[0]]) store.remove(`${next}/${file}`);
    if (stage === 'trial') {
      console.log('started over: close the app, start it again and use it; then run aot pull.');
      return;
    }
  }
  record(chosen, stage === 'trial' ? 'findings' : 'code');

  const incoming = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-'));
  try {
    if (stage === 'trial') {
      fetch(store, `${session.id}/${LESSONS}`, path.join(incoming, LESSONS));
      const found = fs.readFileSync(path.join(incoming, LESSONS), 'utf8');
      fs.mkdirSync(dir, { recursive: true });
      fs.appendFileSync(lessons, found);
      store.write(`${next}/${LESSONS}`, fs.readFileSync(lessons));
      setStage('train');
      const manifest = readManifest(dir);
      if (manifest) {
        fs.writeFileSync(
          path.join(dir, 'app.json'),
          `${JSON.stringify({ ...manifest, pendingTrials: (manifest.pendingTrials ?? 0) + 1 }, null, 2)}\n`,
        );
      }
      const count = found.split('\n').filter(Boolean).length;
      console.log(
        `saved what the trial of ${target} found: ${count} notes.\n` +
          (count
            ? 'Close the app, start it again and use it as before; then run aot pull to save better code.'
            : 'The code lacked nothing; it is ready as it is.'),
      );
      return;
    }
    for (const file of FILES) fetch(store, `${session.id}/${file}`, path.join(incoming, file));
    const before = readManifest(dir);
    const trials =
      options.fresh || !before ? 0 : (before.trials ?? 0) + (before.pendingTrials ?? 0);
    const saved = saveCode(codePath, target, incoming, { engine, app, trials });
    store.write(`${next}/${FILES[0]}`, fs.readFileSync(path.join(dir, FILES[0])));
    setStage('trial');
    console.log(
      `saved ${shown}: ${describeCode(saved)}.\n` +
        'Commit the directory, then set "aot.mode" to "compile" for release builds.' +
        (trials < TRIALS
          ? `\n\n${trials === 0 ? 'Better code' : 'Once more, for what lay behind the places the first trial found'}: close the app, start\n` +
            'it again and use it as before. That start tries this code the way a shipped app runs it.\n' +
            'Then run aot pull, and once more after another start.'
          : ''),
    );
    try {
      checkCode(codePath, target, engineId(config));
    } catch (error) {
      if (!(error instanceof CodeError)) throw error;
      console.log(`\nwarning: ${error.message.replace(/^react-native-quickjs: /u, '')}`);
    }
  } finally {
    fs.rmSync(incoming, { recursive: true, force: true });
  }
}

function status(config) {
  const { codePath } = config.aot;
  const targets = fs.existsSync(codePath)
    ? fs.readdirSync(codePath).filter(d => fs.existsSync(path.join(codePath, d, FILES[0])))
    : [];
  if (targets.length === 0) console.log(`no code is saved in ${codePath}`);
  let bad = 0;
  for (const target of targets) {
    try {
      console.log(`${target}: ${describeCode(checkCode(codePath, target, engineId(config)))}`);
    } catch (error) {
      if (!(error instanceof CodeError)) throw error;
      bad++;
      console.log(`${target}: cannot be used: ${error.message.replace(/^react-native-quickjs: /u, '')}`);
    }
  }
  return bad ? 1 : 0;
}

function storesOf(options) {
  if (options.target === 'android') return androidStores(options);
  if (options.target === 'ios') return simulatorStores();
  return [localStore(desktopBaseDir())];
}

function parse(argv) {
  const options = { project: process.cwd(), target: 'desktop', fresh: false };
  const value = i => {
    if (argv[i] === undefined) throw new Error(`${argv[i - 1]} needs a value`);
    return argv[i];
  };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--project') options.project = path.resolve(value(++i));
    else if (arg === '--pid') options.pid = Number(value(++i));
    else if (arg === '--device') options.serial = value(++i);
    else if (arg === '--app') options.app = value(++i);
    else if (arg === '--fresh') options.fresh = true;
    else if (arg === '--desktop' || arg === '--android' || arg === '--ios') options.target = arg.slice(2);
    else throw new Error(`unknown option ${arg}`);
  }
  options.where =
    options.target === 'android'
      ? 'on the device'
      : options.target === 'ios'
        ? 'in an iOS simulator'
        : `on this machine (looked in ${desktopBaseDir()})`;
  return options;
}

const USAGE = `
react-native-quickjs aot

  pull     save the code a profile build ("aot.mode": "profile") made, replacing
           what is saved ("aot.code", default aot/jit)
  status   the saved code, and whether this version of the engine takes it

  --project <path>   the app (default: the current directory)
  --desktop          the app on this machine (react-native-gpui); the default
  --android          the app on a connected device
  --ios              the app in the iOS simulator
  --device <serial>  which Android device, when several are connected
  --app <id>         which Android app, by application id, when several recorded
  --pid <pid>        which running app, when several are
  --fresh            forget what trial runs found
`;

function main(argv) {
  const [command, ...rest] = argv;
  if (command !== 'pull' && command !== 'status') {
    console.log(USAGE);
    return command === undefined || command === '--help' || command === '-h' ? 0 : 1;
  }
  try {
    const options = parse(rest);
    const config = appConfig(options.project);
    if (command === 'status') return status(config);
    const { mode } = config.aot;
    pullCode(storesOf(options), options, config);
    if (mode === 'profile') {
      console.log(
        '\nnote: "aot.mode" is still "profile". Do not ship or commit it that way.',
      );
    }
    return 0;
  } catch (error) {
    console.error(`[react-native-quickjs] ${error.message.replace(/^react-native-quickjs: /u, '')}`);
    return 1;
  }
}

module.exports = { main, desktopBaseDir, desktopSessions };
