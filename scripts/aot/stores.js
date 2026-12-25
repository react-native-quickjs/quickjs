// Where the sessions of recording builds are (src/runtime/QuickJSAotSession.h):
// a directory on this machine, for desktop apps and the iOS simulator, or one on
// an Android device, reached through adb. Both offer
//
//   describe()             where that is, for messages
//   sessions()             [{ ...session.json, id, alive }], newest first
//   text(path)             a small file's text, or null
//   write(path, data)      write a file, creating its directory
//   get(path, local)       copy a file here; false when it is not there
//   remove(path)           delete a file, if it is there
//
// with paths relative to the store, `<session id>/done` for example.
'use strict';

const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

function isAlive(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    return error.code === 'EPERM';
  }
}

function newestFirst(sessions) {
  return sessions.sort((a, b) => b.started - a.started);
}

function localStore(base) {
  const at = p => path.join(base, p);
  const store = {
    describe: () => base,
    text(p) {
      try {
        return fs.readFileSync(at(p), 'utf8');
      } catch {
        return null;
      }
    },
    write(p, data) {
      fs.mkdirSync(path.dirname(at(p)), { recursive: true });
      fs.writeFileSync(at(p), data);
    },
    get(p, local) {
      if (!fs.existsSync(at(p))) return false;
      fs.copyFileSync(at(p), local);
      return true;
    },
    remove(p) {
      fs.rmSync(at(p), { force: true });
    },
    sessions() {
      if (!fs.existsSync(base)) return [];
      const found = [];
      for (const id of fs.readdirSync(base)) {
        const info = parseSession(store.text(`${id}/session.json`));
        if (info) found.push({ ...info, id, alive: isAlive(info.pid) });
      }
      return newestFirst(found);
    },
  };
  return store;
}

function parseSession(text) {
  try {
    const info = JSON.parse(text);
    return info && Number.isInteger(info.pid) ? info : null;
  } catch {
    return null;
  }
}

function adbPath() {
  const sdk = process.env.ANDROID_HOME || process.env.ANDROID_SDK_ROOT;
  const own = sdk && path.join(sdk, 'platform-tools', process.platform === 'win32' ? 'adb.exe' : 'adb');
  return own && fs.existsSync(own) ? own : 'adb';
}

function runAdb(serial, args, options = {}) {
  const run = spawnSync(adbPath(), [...(serial ? ['-s', serial] : []), ...args], {
    encoding: 'utf8',
    maxBuffer: 64 << 20,
    ...options,
  });
  if (run.error) throw new Error('adb was not found; set ANDROID_HOME or put adb on the PATH');
  return run;
}

function quote(text) {
  return `'${text.replaceAll("'", "'\\''")}'`;
}

// Every app keeps its sessions in its own directory on shared storage.
const ANDROID_SESSIONS = 'files/react-native-quickjs/aot';

// One store per app that has sessions on the device.
function androidStores({ serial, app }) {
  const devices = runAdb(null, ['devices'])
    .stdout.split('\n')
    .slice(1)
    .map(l => l.split('\t'))
    .filter(([, state]) => state?.trim() === 'device')
    .map(([name]) => name);
  if (serial && !devices.includes(serial)) throw new Error(`no device ${serial} (adb devices)`);
  if (devices.length === 0) throw new Error('no Android device is connected (adb devices)');
  if (!serial && devices.length > 1) {
    throw new Error(
      `several devices are connected; choose one with --device:\n${devices.map(d => `  --device ${d}`).join('\n')}`,
    );
  }
  const device = serial ?? devices[0];
  const data = '/sdcard/Android/data';
  const listed = app
    ? [`${data}/${app}/${ANDROID_SESSIONS}`]
    : runAdb(device, ['shell', `ls -d ${data}/*/${ANDROID_SESSIONS} 2>/dev/null`])
        .stdout.split('\n')
        .map(l => l.trim())
        .filter(Boolean);
  return listed.map(base => adbStore(device, base));
}

function adbStore(device, base) {
  const at = p => `${base}/${p}`;
  const shell = command => runAdb(device, ['shell', command]);
  const store = {
    describe: () => `${base} on ${device}`,
    text(p) {
      const run = shell(`cat ${quote(at(p))} 2>/dev/null`);
      return run.status === 0 ? run.stdout : null;
    },
    write(p, data) {
      const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rnqjs-aot-'));
      try {
        const local = path.join(dir, 'file');
        fs.writeFileSync(local, data);
        shell(`mkdir -p ${quote(path.posix.dirname(at(p)))}`);
        const run = runAdb(device, ['push', local, at(p)]);
        if (run.status !== 0) throw new Error(`cannot write ${at(p)}: ${run.stderr.trim()}`);
      } finally {
        fs.rmSync(dir, { recursive: true, force: true });
      }
    },
    get(p, local) {
      return runAdb(device, ['pull', at(p), local]).status === 0;
    },
    remove(p) {
      shell(`rm -f ${quote(at(p))}`);
    },
    sessions() {
      const ids = shell(`ls ${quote(base)} 2>/dev/null`).stdout.split('\n').map(l => l.trim());
      const found = [];
      for (const id of ids.filter(Boolean)) {
        const info = parseSession(store.text(`${id}/session.json`));
        if (!info) continue;
        const alive = shell(`[ -d /proc/${info.pid} ] && echo alive`).stdout.includes('alive');
        found.push({ ...info, id, alive });
      }
      return newestFirst(found);
    },
  };
  return store;
}

// The apps of the booted iOS simulators, whose files are on this machine.
function simulatorStores() {
  const root = path.join(os.homedir(), 'Library', 'Developer', 'CoreSimulator', 'Devices');
  const stores = [];
  const list = dir => {
    try {
      return fs.readdirSync(dir);
    } catch {
      return [];
    }
  };
  for (const device of list(root)) {
    const apps = path.join(root, device, 'data', 'Containers', 'Data', 'Application');
    for (const app of list(apps)) {
      const base = path.join(apps, app, 'Library', 'Caches', 'react-native-quickjs', 'aot');
      if (fs.existsSync(base)) stores.push(localStore(base));
    }
  }
  return stores;
}

module.exports = { androidStores, localStore, simulatorStores };
