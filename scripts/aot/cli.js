// `react-native-quickjs aot <command>`: the AOT workflow of an app.
//
//   aot pull     save the profile of the app's profile build to the path in
//                "aot.profile" (default aot/app.qjsprof)
//
// A profile build ("aot": {"mode": "profile"}) records a profile while it runs,
// in a session directory per app process (src/runtime/QuickJSAotProfile.h).
// `pull` asks a running app to write its profile and waits for it; an app that
// has exited wrote its profile when it closed. The profile counts everything
// the app ran since it started, so one session that walks through the app's
// flows is one profile: `pull` replaces the saved profile with it.
'use strict';

const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');

const APP_CONFIG = path.resolve(__dirname, '..', 'app-config.js');

function appConfig(project) {
  return JSON.parse(execFileSync(process.execPath, [APP_CONFIG, project], { encoding: 'utf8' }));
}

// Mirrors aotProfileBaseDir() in src/runtime/QuickJSAotProfile.cpp.
function desktopBaseDir() {
  if (process.env.RNQJS_AOT_PROFILE_DIR) return process.env.RNQJS_AOT_PROFILE_DIR;
  let base;
  if (process.platform === 'win32') base = process.env.LOCALAPPDATA;
  else if (process.platform === 'darwin') base = path.join(os.homedir(), 'Library', 'Caches');
  else base = process.env.XDG_CACHE_HOME || path.join(os.homedir(), '.cache');
  return path.join(base || os.tmpdir(), 'react-native-quickjs', 'aot');
}

function isAlive(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    return error.code === 'EPERM';
  }
}

function desktopSessions() {
  const base = desktopBaseDir();
  if (!fs.existsSync(base)) return [];
  const sessions = [];
  for (const name of fs.readdirSync(base)) {
    const dir = path.join(base, name);
    let info;
    try {
      info = JSON.parse(fs.readFileSync(path.join(dir, 'session.json'), 'utf8'));
    } catch {
      continue;
    }
    sessions.push({ ...info, dir, alive: isAlive(info.pid) });
  }
  return sessions.sort((a, b) => b.started - a.started);
}

function describe(session) {
  const when = new Date(session.started * 1000).toLocaleString();
  return `${session.app} (pid ${session.pid}, started ${when}${session.alive ? '' : ', exited'})`;
}

function sleep(ms) {
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
}

// Asks a running app for its profile and waits until it is written.
function requestDump(session, timeoutMs = 120000) {
  const done = path.join(session.dir, 'done');
  const before = fs.existsSync(done) ? fs.readFileSync(done, 'utf8') : '';
  fs.writeFileSync(path.join(session.dir, 'request'), '');
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    sleep(100);
    if (!fs.existsSync(done)) continue;
    const now = fs.readFileSync(done, 'utf8');
    if (now === before) continue;
    if (!now.includes(' ok')) throw new Error(`the app could not write its profile (${now.trim()})`);
    return;
  }
  throw new Error(
    `the app did not answer within ${timeoutMs / 1000}s. It writes its profile on its JS ` +
      'thread: is it a release build in "aot.mode": "profile", and responsive?',
  );
}

function summarize(file) {
  let functions = 0;
  let ops = 0;
  for (const line of fs.readFileSync(file, 'utf8').split('\n')) {
    if (!line.startsWith('F ')) continue;
    const found = / ops=(\d+)/u.exec(line);
    if (!found) continue;
    functions++;
    ops += Number(found[1]);
  }
  return { functions, ops };
}

function pullDesktop(options, config) {
  let sessions = desktopSessions();
  if (options.pid !== undefined) sessions = sessions.filter(s => s.pid === options.pid);
  const alive = sessions.filter(s => s.alive);
  let session;
  if (alive.length === 1) session = alive[0];
  else if (alive.length > 1) {
    throw new Error(
      `several profile builds are running; choose one with --pid:\n` +
        alive.map(s => `  --pid ${s.pid}  ${describe(s)}`).join('\n'),
    );
  } else {
    session = sessions.find(s => fs.existsSync(path.join(s.dir, 'profile.qjsprof')));
    if (!session) {
      throw new Error(
        `no profile build has run on this machine (looked in ${desktopBaseDir()}).\n` +
          'Set "aot.mode" to "profile", build a release build, run it and use the app.',
      );
    }
  }
  if (session.alive) {
    console.log(`asking ${describe(session)} for its profile`);
    requestDump(session);
  } else {
    console.log(`using the profile ${describe(session)} wrote when it closed`);
  }
  const target = config.aot.profilePath;
  fs.mkdirSync(path.dirname(target), { recursive: true });
  fs.copyFileSync(path.join(session.dir, 'profile.qjsprof'), target);
  return target;
}

function parse(argv) {
  const options = { project: process.cwd(), target: undefined, pid: undefined };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--project') options.project = path.resolve(argv[++i]);
    else if (arg === '--pid') options.pid = Number(argv[++i]);
    else if (arg === '--desktop' || arg === '--android' || arg === '--ios') options.target = arg.slice(2);
    else throw new Error(`unknown option ${arg}`);
  }
  return options;
}

const USAGE = `
react-native-quickjs aot

  pull   save the profile of a profile build ("aot.mode": "profile") to
         "aot.profile" (default aot/app.qjsprof), replacing the saved one

  --project <path>   the app (default: the current directory)
  --desktop          the app on this machine (react-native-gpui)
  --pid <pid>        which running app, when several are
`;

function main(argv) {
  const [command, ...rest] = argv;
  if (command !== 'pull') {
    console.log(USAGE);
    return command === undefined || command === '--help' || command === '-h' ? 0 : 1;
  }
  try {
    const options = parse(rest);
    const config = appConfig(options.project);
    const target = options.target ?? 'desktop';
    if (target !== 'desktop') {
      throw new Error(`aot pull --${target} is not supported yet; desktop apps only for now`);
    }
    const saved = pullDesktop(options, config);
    const { functions, ops } = summarize(saved);
    console.log(
      `saved ${path.relative(config.appRoot, saved)}: ${functions} functions, ` +
        `${ops.toLocaleString()} ops profiled.\n` +
        'Commit it, then set "aot.mode" to "compile" for release builds.',
    );
    if (config.aot.mode === 'profile') {
      console.log(
        '\nnote: "aot.mode" is still "profile". Do not ship or commit it that way.',
      );
    }
    return 0;
  } catch (error) {
    console.error(`[react-native-quickjs] ${error.message}`);
    return 1;
  }
}

module.exports = { main, desktopBaseDir, desktopSessions };
