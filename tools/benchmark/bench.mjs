#!/usr/bin/env node
/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

import { execFileSync, spawnSync } from "node:child_process";
import {
  existsSync,
  mkdirSync,
  readFileSync,
  writeFileSync,
  appendFileSync,
  readlinkSync,
  fstatSync,
  statSync,
} from "node:fs";
import { join, dirname, resolve, relative, basename } from "node:path";
import { fileURLToPath } from "node:url";
import * as device from "./lib/device.mjs";
import * as hermes from "./lib/hermes.mjs";
import * as js3 from "./jetstream3/jetstream3.mjs";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "..", "..");
const WORKLOADS = join(HERE, "workloads");
const OCTANE = join(HERE, "octane");
const KERNELS = join(HERE, "kernels");
const LIB = join(HERE, "lib");
const HARNESS = join(LIB, "harness.js");
const BCCACHE = join(ROOT, "tools", "bytecode", "bccache");
/* Files bench.mjs writes for a run (a workload joined with its harness, a
   kernel file rewritten for one row) live here, never in /tmp. */
const SCRATCH = join(ROOT, "build-bench", "tmp");

function scratchFile(stem, ext) {
  mkdirSync(SCRATCH, { recursive: true });
  return join(
    SCRATCH,
    `${stem}-${process.pid}-${Math.random().toString(36).slice(2)}${ext}`,
  );
}

/* Every qjs row runs qjsc bytecode, the program an app ships: the file is
   compiled once by the qjsc of the engine's own build (beside its qjs-bench,
   or the host qjsc built with a device's flags) and cached by
   tools/bytecode/bccache. Code a workload compiles at run time (eval, new
   Function) still compiles there, with the runtime's fast mode. Other engines
   take the source. */
function qjscFor(engine) {
  if (engine.device) return engine.device.qjsc;
  const p = join(dirname(engine.bin), "qjsc");
  if (!existsSync(p))
    fail(`no qjsc beside ${engine.bin}: build the qjsc target of that build`);
  return p;
}
function toBytecode(engine, file) {
  if (engine.kind !== "qjs") return file;
  return execFileSync(BCCACHE, ["--qjsc", qjscFor(engine), file], {
    encoding: "utf8",
  }).trim();
}

function fail(msg, code = 2) {
  console.error(`bench: ${msg}`);
  process.exit(code);
}

function parseArgs(argv) {
  const out = {
    _: [],
    rows: [],
    skip: [],
    engines: [],
    suites: [],
    ab: [],
    list: false,
    json: false,
    partial: null,
    save: false,
    against: null,
    mem: false,
    no_mem: false,
    reps: 1,
    min_ms: 100,
    min_ms_set: false,
    scale: 1,
    scale_set: false,
    n: null,
    ab_label: null,
    device: false,
    startup_source: false,
    ab_only: false,
    ab_baseline: null,
    all: false,
    js3_iterations: null,
    js3_worst: null,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--rows") out.rows.push(argv[++i]);
    else if (a === "--skip") out.skip.push(argv[++i]);
    else if (a === "--engine") out.engines.push(argv[++i]);
    else if (a === "--suite") out.suites.push(argv[++i]);
    else if (a === "--ab") out.ab.push(argv[++i]);
    else if (a === "--list") out.list = true;
    else if (a === "--json") out.json = true;
    else if (a === "--partial") out.partial = argv[++i];
    else if (a === "--save") {
      const nx = argv[i + 1];
      out.save = nx && !nx.startsWith("--") ? (i++, nx) : true;
    } else if (a === "--against") out.against = argv[++i];
    else if (a === "--mem") out.mem = true;
    else if (a === "--no-mem") out.no_mem = true;
    else if (a === "--device") out.device = true;
    else if (a === "--startup-source") out.startup_source = true;
    else if (a === "--reps") out.reps = Math.max(1, Number(argv[++i]));
    else if (a === "--min-ms") {
      out.min_ms = Number(argv[++i]);
      out.min_ms_set = true;
    } else if (a === "--scale") {
      out.scale = Number(argv[++i]);
      out.scale_set = true;
    } else if (a === "--n") out.n = argv[++i];
    else if (a === "--label") out.ab_label = argv[++i];
    else if (a === "--baseline") out.ab_baseline = argv[++i];
    else if (a === "--ab-only") out.ab_only = true;
    else if (a === "--all") out.all = true;
    else if (a === "--js3-iterations") out.js3_iterations = Number(argv[++i]);
    else if (a === "--js3-worst-case") out.js3_worst = Number(argv[++i]);
    else if (a === "-h" || a === "--help") out.help = true;
    else if (a.startsWith("--")) fail(`unknown flag: ${a}`);
    else out._.push(a);
  }
  return out;
}

function usage() {
  console.log(`usage: bench.mjs [suites...] [options]

suites:
  react minireact rn primitives data strings surface suspense modern arrayholes jsonparse
  octane jetstream3 compiler jit calls startup

options:
  --rows a,b,c         only run rows matching (substring)
  --skip a,b,c         exclude rows matching
  --all                include the octane rows held back by default, and the
                       jetstream3 workloads outside JetStream's default set
  --engine E           add an engine (qjs always added): hermes, or for
                       jetstream3 only: regvm (build-regvm/qjs-bench), node
                       (the generated per-workload entry, main context),
                       node-shell (cli.js in node:vm contexts),
                       bun, bun-aot (bun build --compile --bytecode shell),
                       bun-canary-aot (per-workload bundle, bun canary
                       build --compile --aot; BUN_CANARY_BIN)
  --js3-iterations N   jetstream3: override every workload's iteration count
  --js3-worst-case N   jetstream3: override the worst-case count (< iterations)
  --ab a=/x,b=/y       A/B compare two binaries (alias for --engine)
  --reps N             process reps (default 1)
  --min-ms N           workload calibration floor (default 100)
  --scale N            multiply every workload's n (default 1)
  --n N                one-shot for startup: bundle path (timed as its qjsc
                       bytecode; --startup-source times the source instead)
  --mem / --no-mem     capture/don't capture engine memory per row
  --save [file]        record to baseline
  --against [file]     compare, exit 1 on regression (pinned iters)
  --label <name>       label the --ab arm
  --baseline <file>    baseline to read pinned iters from
  --json               machine-readable
  --partial FILE       append each finished row/engine result to FILE as one JSON line
                       (default with --json and stdout redirected to X.json: X.partial.jsonl)
  --list               list rows and exit
  --device             run on a connected Android device
  -h, --help           this help

octane rows reported by default exclude splay, gbemu, regexp and pdfjs, which
the engine already wins or ties, so the geomean measures the rows being worked
on rather than being pulled toward 1x. Pass --all to score all thirteen.`);
}

const SUITES = [
  { kind: "workload", name: "react", file: "10-react.js" },
  { kind: "workload", name: "minireact", file: "11-minireact.js" },
  { kind: "workload", name: "ic", file: "15-inline-caches.js" },
  { kind: "workload", name: "rn", file: "20-rn-props.js" },
  { kind: "workload", name: "arrayholes", file: "25-array-holes.js" },
  { kind: "workload", name: "primitives", file: "30-primitives.js" },
  { kind: "workload", name: "data", file: "40-data.js" },
  { kind: "workload", name: "strings", file: "50-strings.js" },
  { kind: "workload", name: "surface", file: "60-surface.js" },
  { kind: "workload", name: "suspense", file: "70-suspense.js" },
  { kind: "workload", name: "modern", file: "80-modern.js" },
  { kind: "workload", name: "jsonparse", file: "90-jsonparse.js" },
  { kind: "workload", name: "prosemirror", file: "95-prosemirror.js" },
  { kind: "octane", name: "octane" },
  { kind: "jetstream3", name: "jetstream3" },
  { kind: "kernels", name: "compiler", file: "compiler_bench.js" },
  { kind: "kernels", name: "jit", file: "jit_bench.js" },
  { kind: "calls", name: "calls" },
  { kind: "startup", name: "startup" },
];

function selectedSuites(args) {
  const reqs = (args.suites.length ? args.suites : []).concat(args._);
  if (reqs.length === 0) return SUITES.slice();
  const out = [];
  for (const r of reqs) {
    const s = SUITES.find((x) => x.name === r);
    if (!s) fail(`unknown suite: ${r}`);
    out.push(s);
  }
  return out;
}

function allRows(suites) {
  const out = [];
  for (const s of suites) {
    if (s.kind === "workload") {
      const text = readFileSync(join(WORKLOADS, s.file), "utf8");
      for (const m of text.matchAll(
        /bench\(\{[\s\S]{0,120}?name:\s*['"]([^'"]+)['"]/g,
      ))
        if (!m[1].endsWith("/"))
          out.push({ id: m[1], suite: s.name, name: m[1] });
      if (s.name === "jsonparse" && text.includes("addJsonParseRows(")) {
        const names = [
          "int-array-2000",
          "dbl-array-2000",
          "repeated-objects-800",
          "small-nested",
          "large-flat-300",
          "string-heavy-120",
          "escaped-nonascii",
          "network-payload",
          "network-reviver",
        ];
        const modes = ["parse-only", "traversal-only", "parse-consume"];
        for (const name of names)
          for (const mode of modes) {
            const id = `jsonparse/${name}/${mode}`;
            out.push({ id, suite: s.name, name: id });
          }
      }
    } else if (s.kind === "octane") {
      if (!existsSync(join(OCTANE, "corpus", "MANIFEST.json"))) return out;
      for (const f of readFileSync(
        join(OCTANE, "corpus", "MANIFEST.json"),
        "utf8",
      ).matchAll(/"row":\s*"([^"]+)"/g))
        out.push({ id: `octane/${f[1]}`, suite: "octane", name: f[1] });
    } else if (s.kind === "jetstream3") {
      let list = [];
      try {
        list = js3.workloads();
      } catch (err) {
        process.stderr.write(`[bench] jetstream3: ${err.message}\n`);
      }
      for (const w of list)
        out.push({
          id: `jetstream3/${w.name}`,
          suite: "jetstream3",
          name: w.name,
          js3default: w.default,
        });
    } else if (s.kind === "kernels") {
      const text = readFileSync(join(KERNELS, s.file), "utf8");
      for (const m of text.matchAll(/bench\("([^"]+)"/g))
        out.push({ id: `${s.name}/${m[1]}`, suite: s.name, name: m[1] });
    } else if (s.kind === "calls") {
      for (const sh of knownCalls())
        out.push({ id: `calls/${sh}`, suite: "calls", name: sh });
    } else if (s.kind === "startup") {
      for (const p of ["load-only", "register-only", "entry", "force-all"])
        out.push({ id: `startup/${p}`, suite: "startup", name: p });
    }
  }
  return out;
}

let _knownCalls = null;
function knownCalls() {
  if (_knownCalls) return _knownCalls;
  try {
    _knownCalls = execFileSync(binPath("native-call-bench"), ["--list"], {
      encoding: "utf8",
    })
      .trim()
      .split("\n");
  } catch {
    _knownCalls = [];
  }
  return _knownCalls;
}

/* Octane rows held out of the default run.
 *
 * Octane's geomean counts every row equally, so four rows the engine already
 * wins or nearly ties -- splay, gbemu, regexp, pdfjs -- move it as much as the
 * compute-heavy rows that are the actual target, and they pull it toward 1x.
 * The default run scores only the rows the work is aimed at; `--all` puts the
 * whole suite back. */
const OCTANE_DEFAULT_SKIP = ["splay", "gbemu", "regexp", "pdfjs"];

function filterRows(rows, args) {
  const wants = args.rows.flatMap((s) => s.split(",")).filter(Boolean);
  const skips = args.skip.flatMap((s) => s.split(",")).filter(Boolean);
  const held = args.all ? [] : OCTANE_DEFAULT_SKIP;
  return rows.filter((r) => {
    if (wants.length && !wants.some((w) => r.id.includes(w))) return false;
    if (skips.length && skips.some((w) => r.id.includes(w))) return false;
    if (r.suite === "octane" && held.includes(r.name)) return false;
    /* JetStream's own default set, unless --all. */
    if (r.suite === "jetstream3" && !args.all && !r.js3default) return false;
    return true;
  });
}

function binPath(name) {
  const candidates = [
    join(ROOT, "build-release", name),
    join(ROOT, "build", name),
  ];
  for (const p of candidates) if (existsSync(p)) return p;
  process.stderr.write(
    `[bench] ${name} not found; building Release binaries...\n`,
  );
  execFileSync(
    "cmake",
    ["-B", join(ROOT, "build-release"), "-DCMAKE_BUILD_TYPE=Release"],
    { stdio: "inherit" },
  );
  execFileSync(
    "cmake",
    ["--build", join(ROOT, "build-release"), "-j8", "--target", name],
    { stdio: "inherit" },
  );
  const p = join(ROOT, "build-release", name);
  if (!existsSync(p)) fail(`failed to build ${name}`);
  return p;
}

const MB = 64 * 1024 * 1024;
function launch(engine, argv, opts = {}) {
  if (engine.device && engine.kind === "hermes")
    return device.deviceHermesRun(engine.device.hermes, argv);
  if (engine.device) return device.deviceRun(engine.device.qjs, argv);
  return spawnSync(engine.bin, argv, {
    encoding: "utf8",
    maxBuffer: MB,
    ...opts,
  });
}

function enginesFromArgs(args, hermesHost) {
  const out = [];
  const hasAb = args.ab.length > 0;
  if (!hasAb)
    out.push({ id: "qjs", bin: binPath("qjs-bench"), kind: "qjs", extra: [] });
  for (const a of args.ab) {
    const m = a.match(/^([^=]+)=(.+)$/);
    if (!m) fail(`--ab expects label=path, got ${a}`);
    out.push({ id: m[1], bin: resolve(m[2]), kind: "qjs", extra: [] });
  }
  for (const e of args.engines) {
    if (e === "hermes") {
      const h =
        process.env.HERMES_BIN ||
        hermesHost?.hermes ||
        "/Users/ammarahmed/Work/hermes/hermes/build_release/bin/hermes";
      if (h && existsSync(h))
        out.push({ id: "hermes", bin: h, kind: "hermes", extra: ["-O"] });
      else console.error(`bench: hermes not found at ${h}, skipping`);
    } else if (e === "qjs") {
      /* already handled */
    } else if (e === "regvm") {
      const p =
        process.env.QJS_REGVM_BENCH || join(ROOT, "build-regvm", "qjs-bench");
      if (!existsSync(p))
        fail(
          `regvm engine not built: cmake -B build-regvm -DQJS_REGVM=ON && cmake --build build-regvm --target qjs-bench`,
        );
      out.push({ id: "regvm", bin: p, kind: "qjs", extra: [] });
    } else if (e === "node") {
      out.push({ id: "node", bin: process.execPath, kind: "node", extra: [] });
    } else if (e === "node-jitless") {
      /* jetstream3 only: the node column's per-workload entry run with V8's JIT off. */
      out.push({ id: "node-jitless", bin: process.execPath, kind: "node", extra: ["--jitless"] });
    } else if (e === "node-shell") {
      /* jetstream3 only: node through cli.js and shell-node.cjs (each
         workload in a node:vm context, where V8 reaches globals through
         interceptors: up to 35x slower on global-heavy rows). */
      out.push({ id: "node-shell", bin: process.execPath, kind: "node", shell: true, extra: [] });
    } else if (e === "bun") {
      out.push({ id: "bun", bin: process.env.BUN_BIN || "bun", kind: "bun", extra: [] });
    } else if (e === "bun-aot") {
      out.push({ id: "bun-aot", bin: null, kind: "bun-aot", extra: [] });
    } else if (e === "bun-canary-aot") {
      out.push({
        id: "bun-canary-aot",
        bin: js3.bunCanaryBin(),
        kind: "bun-canary-aot",
        extra: [],
      });
    } else fail(`unknown engine: ${e}`);
  }
  if (out.length === 0)
    out.push({ id: "qjs", bin: binPath("qjs-bench"), kind: "qjs", extra: [] });
  return out;
}

function loadBaseline(path) {
  if (!path) return null;
  const p = path === true ? join(HERE, "baseline.json") : path;
  if (!existsSync(p)) return null;
  return JSON.parse(readFileSync(p, "utf8"));
}

function pinnedFromBaseline(baseline, suite, row) {
  if (!baseline || !baseline.rows) return null;
  for (const r of baseline.rows) {
    if (r.name === row && (r.suite === suite || !r.suite) && r.pinned_iters)
      return r.pinned_iters;
  }
  return null;
}

function median(xs) {
  const a = xs.slice().sort((x, y) => x - y);
  const n = a.length;
  if (n === 0) return 0;
  return n % 2 ? a[(n - 1) >> 1] : (a[n / 2 - 1] + a[n / 2]) / 2;
}

function geomean(xs) {
  const ls = xs.filter((x) => x > 0 && isFinite(x));
  if (ls.length === 0) return 0;
  return Math.exp(ls.reduce((s, x) => s + Math.log(x), 0) / ls.length);
}

function runWorkload(suite, row, engine, args, baselineIters) {
  const src = readFileSync(join(WORKLOADS, suite.file), "utf8");
  const harness = readFileSync(HARNESS, "utf8");
  const tail = "__BENCH_REPORT__();";
  const pinnedMap = baselineIters || {};
  const pinned = JSON.stringify(pinnedMap);
  const combined =
    harness.replace(
      "var __SINK__",
      `var __BENCH_PINNED_ITERS__ = ${pinned};\nvar __SINK__`,
    ) +
    src +
    tail;
  const tmp = scratchFile("workload", ".js");
  writeFileSync(tmp, combined);
  const wantMem = args.mem || engine.kind === "qjs";
  let input;
  try {
    input = toBytecode(engine, tmp);
  } catch (e) {
    spawnSync("rm", [tmp], { stdio: "ignore" });
    return { error: `qjsc: ${String(e.message || e).slice(0, 200)}` };
  }
  const argv = engine.extra.concat(wantMem ? ["--mem"] : [], [input]);
  const p = launch(engine, argv);
  try {
    spawnSync("rm", [tmp], { stdio: "ignore" });
  } catch {}
  if (p.status !== 0 && p.stdout === "") {
    return {
      error:
        "engine failed: " +
        (p.stderr || "").split("\n").slice(0, 3).join(" | "),
    };
  }
  const results = {};
  let mem = null;
  const scan = (s) => {
    for (const line of (s || "").split("\n")) {
      if (line.startsWith("##BENCH## ")) {
        try {
          const b = JSON.parse(line.slice("##BENCH## ".length));
          if (b.name)
            results[b.name] = {
              ns: b.medNs,
              iters: b.iters,
              spread: b.spreadPct,
              error: b.error,
            };
        } catch {}
      } else if (line.startsWith("##MEM## ")) {
        try {
          mem = JSON.parse(line.slice("##MEM## ".length));
        } catch {}
      }
    }
  };
  scan(p.stdout);
  if (!mem) scan(p.stderr);
  if (Object.keys(results).length === 0)
    return {
      error: "no ##BENCH## lines",
      stderr: (p.stderr || "").slice(0, 200),
    };
  return { results, mem };
}

function runOctane(suite, row, engine, args) {
  const corpusDir = join(OCTANE, "corpus");
  const file = join(corpusDir, `${row}.js`);
  if (!existsSync(file)) return { error: "row not in corpus" };
  const wantMem = args.no_mem ? false : args.mem || engine.kind === "qjs";
  let input;
  try {
    input = toBytecode(engine, file);
  } catch (e) {
    return { error: `qjsc: ${String(e.message || e).slice(0, 200)}` };
  }
  const argv = engine.extra.concat(["--stats"], wantMem ? ["--mem"] : [], [
    input,
  ]);
  const p = launch(engine, argv, { timeout: 300000 });
  if (p.status !== 0)
    return { error: "engine failed", stderr: (p.stderr || "").slice(0, 200) };
  let stats = null;
  let score = null;
  let mem = null;
  for (const line of [
    ...(p.stdout || "").split("\n"),
    ...(p.stderr || "").split("\n"),
  ]) {
    if (line.startsWith("##STATS## ")) {
      try {
        stats = JSON.parse(line.slice("##STATS## ".length));
      } catch {}
    } else if (line.startsWith("##MEM## ")) {
      try {
        mem = JSON.parse(line.slice("##MEM## ".length));
      } catch {}
    } else if (line.startsWith("Score: ")) {
      score = Number(line.slice(7).trim());
    }
  }
  if (!score)
    return { error: "no Score: line", stderr: (p.stderr || "").slice(0, 200) };
  return { score, stats, mem };
}

/* One JetStream workload through JetStream's own cli.js driver, run from the
 * submodule with the engine's shell shim; the score is the driver's
 * "<name> Score" line. Non-qjs engines (node, bun, bun-aot) run this suite only. */
function runJetStream3(suite, row, engine, args) {
  const driver = js3.driverArgs(row, {
    iterations: args.js3_iterations,
    worstCase: args.js3_worst,
  });
  let tail = ["--"].concat(js3.shimArgs(), driver);
  let argv;
  let mf = null;
  let mem = null;
  const wantMem = engine.kind === "qjs" && !args.no_mem;
  if (engine.kind === "qjs" && !engine.device) {
    /* The workload's scripts run from qjsc bytecode: each is compiled from
       the JetStream directory under the name the driver loads it by (so the
       bytecode carries the same file names), and the shim's load() reads
       the manifest. */
    const manifest = {};
    try {
      for (const f of js3.scriptFiles(row)) {
        const name = existsSync(join(js3.JS3, f.url)) ? f.url : f.path;
        manifest[f.url] = execFileSync(
          BCCACHE,
          ["--qjsc", qjscFor(engine), name],
          { cwd: js3.JS3, encoding: "utf8" },
        ).trim();
      }
      for (const t of js3.textScripts(row)) {
        manifest[t.text] = execFileSync(
          BCCACHE,
          ["--qjsc", qjscFor(engine), t.path],
          { cwd: js3.JS3, encoding: "utf8" },
        ).trim();
      }
    } catch (e) {
      return { error: `qjsc: ${String(e.message || e).slice(0, 200)}` };
    }
    mf = scratchFile(`js3-${row}`, ".json");
    writeFileSync(mf, JSON.stringify(manifest));
    tail = ["--"].concat(js3.shimArgs(), [`--js3-bc=${mf}`], driver);
  }
  if (engine.kind === "qjs")
    argv = engine.extra.concat(
      ["--shell"],
      js3.needsIntl(row) ? ["--intl"] : [],
      wantMem ? ["--mem"] : [],
      [js3.SHELL_QJS],
      tail,
    );
  else if (engine.kind === "node" && !engine.shell) {
    /* node runs the same generated entry bun-canary-aot compiles: the
       workload in node's main context, so V8 is measured without node:vm's
       global interceptors. */
    let entry;
    try {
      entry = js3.aotEntry(row, { iterations: args.js3_iterations, worstCase: args.js3_worst });
    } catch (e) {
      return { error: `entry: ${e.message}` };
    }
    const p = launch(engine, engine.extra.concat([entry]), { cwd: dirname(entry), timeout: 1800000 });
    const out = (p.stdout || "") + "\n" + (p.stderr || "");
    const { score, sub } = js3.parseOutput(row, out);
    if (p.status !== 0 || !score) {
      const err = /^(JetStream3 failed: .*|.*Error: .*)$/m.exec(out);
      return { error: err ? err[1].slice(0, 200) : `exit ${p.status}, no score` };
    }
    return { score, sub };
  } else if (engine.kind === "node" || engine.kind === "bun")
    argv = engine.extra.concat([js3.SHELL_NODE], tail);
  else if (engine.kind === "bun-aot") argv = tail;
  else if (engine.kind === "bun-canary-aot") {
    const b = js3.buildBunCanaryAot(row, {
      iterations: args.js3_iterations,
      worstCase: args.js3_worst,
    });
    if (b.error) return { error: b.error };
    const p = launch({ bin: b.exe }, [], { cwd: dirname(b.exe), timeout: 1800000 });
    const out = (p.stdout || "") + "\n" + (p.stderr || "");
    const { score, sub } = js3.parseOutput(row, out);
    if (p.status !== 0 || !score) {
      const err = /^(JetStream3 failed: .*|error: .*|.*Error: .*)$/m.exec(out);
      return { error: err ? err[1].slice(0, 200) : `exit ${p.status}, no score` };
    }
    return { score, sub, ms: b.buildMs, bytes: b.bytes };
  } else return { error: `jetstream3 does not run on ${engine.kind}` };
  const p = launch(engine, argv, { cwd: js3.JS3, timeout: 1800000 });
  if (mf) spawnSync("rm", [mf], { stdio: "ignore" });
  const out = (p.stdout || "") + "\n" + (p.stderr || "");
  for (const line of (p.stderr || "").split("\n"))
    if (line.startsWith("##MEM## "))
      try {
        mem = JSON.parse(line.slice("##MEM## ".length));
      } catch {}
  const { score, sub } = js3.parseOutput(row, out);
  const err = /^(uncaught: .*|Error: .*|.*JetStream3 failed: .*)$/m.exec(out);
  if (p.status !== 0 || !score)
    return {
      error: err
        ? err[1].slice(0, 200)
        : p.error
          ? String(p.error.message || p.error)
          : `exit ${p.status}, no score`,
    };
  return { score, sub, mem };
}

function runKernels(suite, row, engine, args) {
  const kernelFile = join(KERNELS, suite.file);
  let text = readFileSync(kernelFile, "utf8");
  if (
    !new RegExp(
      `bench\\("${row.replace(/[-/\\^$*+?.()|[\]{}]/g, "\\$&")}",\\s*`,
    ).test(text)
  )
    return { error: "kernel not found" };
  text = text.replace(/var CB_FILTER = "[^"]*";/, `var CB_FILTER = "${row}";`);
  text = text.replace(
    /var CB_REPS = \d+;/,
    `var CB_REPS = ${Math.max(1, args.reps)};`,
  );
  const wantMem = args.mem || engine.kind === "qjs";
  const tmp = scratchFile("kernel", ".js");
  writeFileSync(tmp, text);
  let input;
  try {
    input = toBytecode(engine, tmp);
  } catch (e) {
    spawnSync("rm", [tmp], { stdio: "ignore" });
    return { error: `qjsc: ${String(e.message || e).slice(0, 200)}` };
  }
  const argv = engine.extra.concat(wantMem ? ["--mem"] : [], [input]);
  const p = launch(engine, argv, { timeout: 300000 });
  try {
    spawnSync("rm", [tmp], { stdio: "ignore" });
  } catch {}
  if (p.status !== 0 && !(p.stdout || "").includes("##CB2##"))
    return {
      error:
        "engine failed: " +
        (p.stderr || "").split("\n").slice(0, 3).join(" | "),
    };
  let cb2 = null,
    mem = null;
  for (const line of [
    ...(p.stdout || "").split("\n"),
    ...(p.stderr || "").split("\n"),
  ]) {
    if (line.startsWith("##CB2## ")) {
      const m = line.split(/\s+/);
      cb2 = {
        name: row,
        ms: Number(m[2]),
        iters: Number(m[3]),
        sum: m[4],
        score: Number(m[5]),
      };
    } else if (line.startsWith("##MEM## ")) {
      try {
        mem = JSON.parse(line.slice("##MEM## ".length));
      } catch {}
    } else if (line.startsWith("##CBFAIL## "))
      return { error: line.slice("##CBFAIL## ".length) };
  }
  if (!cb2 || cb2.ms < 0) return { error: "no valid ##CB2## line" };
  return {
    ns: cb2.ms * 1e6,
    ms: cb2.ms,
    score: cb2.score,
    iters: cb2.iters,
    mem,
  };
}

function runCalls(suite, row, engine, args) {
  const bench = engine.device
    ? engine.device.calls
    : binPath("native-call-bench");
  const N1 = 100000,
    N2 = 1000000;
  function timeAt(n) {
    const p = engine.device
      ? device.deviceCallRun(bench, [row, String(n)])
      : spawnSync(bench, [row, String(n)], {
          encoding: "utf8",
          maxBuffer: 64 * 1024 * 1024,
        });
    const m = /^##CALL## (\S+) ([\d.]+) (\d+)$/m.exec(p.stdout || "");
    return m ? Number(m[2]) : null;
  }
  const t1 = timeAt(N1),
    t2 = timeAt(N2);
  if (t1 == null || t2 == null) return { error: "engine failed" };
  const ns = (t2 * N2 - t1 * N1) / (N2 - N1);
  return { ns: ns > 0 ? ns : t2 };
}

function runStartup(suite, row, engine, args, baselineIters) {
  if (!args.n || !existsSync(args.n))
    return { error: "startup needs a bundle/file (--n <path>)" };
  let best = Infinity,
    stats = null;
  /* An app loads its bundle as bytecode; --startup-source times compiling the
     source instead. */
  let input = args.n;
  if (!args.startup_source) {
    try {
      input = toBytecode(engine, args.n);
    } catch (e) {
      return { error: `qjsc: ${String(e.message || e).slice(0, 200)}` };
    }
  }
  for (let i = 0; i < (args.reps > 1 ? args.reps : 5); i++) {
    const argv = engine.extra.concat(["--stats"], [input]);
    const p = launch(engine, argv, { timeout: 120000 });
    if (p.status !== 0) continue;
    for (const line of (p.stderr || "").split("\n")) {
      if (line.startsWith("##STATS## ")) {
        try {
          stats = JSON.parse(line.slice("##STATS## ".length));
        } catch {}
        break;
      }
    }
    if (stats && stats.evalMs < best) best = stats.evalMs;
  }
  if (!stats) return { error: "no ##STATS## line" };
  return { ms: best, boot: stats.startupMs, malloc: stats.mallocSize };
}

function runnerFor(suite) {
  if (suite.kind === "workload") return runWorkload;
  if (suite.kind === "octane") return runOctane;
  if (suite.kind === "jetstream3") return runJetStream3;
  if (suite.kind === "kernels") return runKernels;
  if (suite.kind === "calls") return runCalls;
  if (suite.kind === "startup") return runStartup;
  return () => ({ error: "no runner" });
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  if (args.help) {
    usage();
    return;
  }
  if (args.list) {
    const suites = selectedSuites(args);
    const rows = allRows(suites);
    const filtered = filterRows(rows, args);
    for (const s of suites) {
      console.log(`\n[${s.name}]`);
      for (const r of filtered.filter((x) => x.suite === s.name))
        console.log("  " + r.id);
    }
    console.log(`\n${filtered.length} row(s) across ${suites.length} suite(s)`);
    return;
  }

  let hermesHost = null;
  if (args.engines.includes("hermes") && !process.env.HERMES_BIN) {
    try {
      hermesHost = await hermes.ensureHostHermes();
    } catch (err) {
      console.error(`bench: hermes unavailable: ${err.message}`);
    }
  }
  const engines = enginesFromArgs(args, hermesHost);
  if (args.device) {
    try {
      const built = device.crossBuild(join(ROOT, "engine", "quickjs-ng"));
      for (const e of engines) if (e.kind === "qjs") e.device = built;
      if (args.engines.includes("hermes")) {
        const androidHermes = await hermes.ensureAndroidHermes();
        const he = engines.find((e) => e.kind === "hermes");
        if (he) he.device = { hermes: androidHermes };
      }
    } catch (err) {
      fail(`device: ${err.message}`);
    }
  }
  const baseline = loadBaseline(args.against || args.ab_baseline);
  const suites = selectedSuites(args);
  if (
    suites.some((s) => s.kind === "octane") &&
    !existsSync(join(OCTANE, "corpus", "MANIFEST.json"))
  ) {
    process.stderr.write("[bench] building octane corpus...\n");
    execFileSync(process.execPath, [join(OCTANE, "build-octane.mjs")], {
      stdio: "inherit",
    });
  }
  if (suites.some((s) => s.kind === "jetstream3")) {
    js3.prepareAssets();
    for (const e of engines)
      if (e.kind === "bun-aot") e.bin = js3.buildBunAot();
  }
  const all = allRows(suites);
  const rows = filterRows(all, args);
  if (rows.length === 0) fail("no rows after filter");

  const perEngine = {};
  for (const e of engines) perEngine[e.id] = {};

  function pinnedMapForFile(baseline, suiteName) {
    if (!baseline || !baseline.rows) return null;
    const m = {};
    let any = false;
    for (const r of baseline.rows) {
      if (r.suite === suiteName && r.pinned_iters) {
        m[r.name] = r.pinned_iters;
        any = true;
      }
    }
    return any ? m : null;
  }

  /* One JSON line per finished (row, engine), so a long run can be read before it ends. */
  let partialPath = args.partial;
  if (!partialPath && args.json) {
    try {
      if (fstatSync(1).isFile())
        partialPath = readlinkSync("/proc/self/fd/1").replace(/\.json$/, "") + ".partial.jsonl";
    } catch {}
  }
  if (partialPath) writeFileSync(partialPath, "");
  const notePartial = (rowId, engineId, v) => {
    if (!partialPath) return;
    const { ns, ms, score, iters, error } = v || {};
    appendFileSync(partialPath, JSON.stringify({ id: rowId, engine: engineId, ns, ms, score, iters, error }) + "\n");
  };

  let counter = 0,
    total = rows.length * engines.length;
  for (const s of suites) {
    const suite = s;
    const run = runnerFor(suite);
    const suiteRows = rows.filter((r) => r.suite === s.name);
    if (!suiteRows.length) continue;
    if (suite.kind === "workload") {
      const wanted = new Set(suiteRows.map((r) => r.name));
      for (const e of engines) {
        const pinned = baseline ? pinnedMapForFile(baseline, s.name) : null;
        process.stderr.write(
          `\r[${++counter}/${total}] ${s.name} on ${e.id}   `,
        );
        const r0 =
          e.kind !== "qjs" && e.kind !== "hermes"
            ? { error: `${e.id} runs the jetstream3 suite only` }
            : run(suite, null, e, args, pinned);
        if (r0.error) {
          for (const r of suiteRows)
            perEngine[e.id][r.id] = { error: r0.error };
        } else {
          for (const r of suiteRows) {
            const res = r0.results && r0.results[r.name];
            perEngine[e.id][r.id] = res
              ? { ...res, mem: r0.mem }
              : { error: "row not produced" };
          }
        }
        for (const r of suiteRows) notePartial(r.id, e.id, perEngine[e.id][r.id]);
      }
    } else {
      for (const r of suiteRows) {
        for (const e of engines) {
          const pinned = baseline
            ? pinnedFromBaseline(baseline, r.suite, r.name)
            : null;
          process.stderr.write(
            `\r[${++counter}/${total}] ${r.id} on ${e.id}   `,
          );
          perEngine[e.id][r.id] =
            suite.kind !== "jetstream3" && e.kind !== "qjs" && e.kind !== "hermes"
              ? { error: `${e.id} runs the jetstream3 suite only` }
              : run(suite, r.name, e, args, pinned);
          notePartial(r.id, e.id, perEngine[e.id][r.id]);
        }
      }
    }
  }
  process.stderr.write("\n");

  const memOn = args.no_mem
    ? false
    : args.mem || engines.some((e) => e.kind === "qjs");
  const rowMetric = (r, v) =>
    v.score ? "score" : r.suite === "startup" ? "ms" : "ns";

  if (args.json) {
    const out = { rows: [], engines: engines.map((e) => e.id), mem: memOn };
    for (const r of rows) {
      const o = { id: r.id, suite: r.suite };
      for (const e of engines) {
        const v = perEngine[e.id][r.id] || {};
        o[e.id] = {
          ns: v.ns,
          ms: v.ms,
          score: v.score,
          iters: v.iters,
          mem: memOn ? v.mem : undefined,
          error: v.error,
        };
      }
      out.rows.push(o);
    }
    console.log(JSON.stringify(out, null, 2));
    return;
  }

  for (const e of engines) {
    if (!perEngine[e.id]) continue;
    console.log(`\n[${e.id}]`);
    const idW = Math.max(...rows.map((r) => r.id.length));
    const numW = 12;
    console.log(`  ${"row".padEnd(idW)}  ${"value".padStart(numW)}`);
    for (const r of rows) {
      const v = perEngine[e.id][r.id] || {};
      const m = rowMetric(r, v);
      if (v.error)
        console.log(`  ${r.id.padEnd(idW)}  ${"(error: " + v.error + ")"}`);
      else if (m === "score")
        console.log(`  ${r.id.padEnd(idW)}  ${String(v.score).padStart(numW)}`);
      else if (m === "ms")
        console.log(
          `  ${r.id.padEnd(idW)}  ${v.ms != null ? v.ms.toFixed(2) + " ms" : "-"}`,
        );
      else
        console.log(
          `  ${r.id.padEnd(idW)}  ${v.ns != null ? v.ns.toFixed(1) : "-"}  ${v.spread != null ? "spread=" + v.spread.toFixed(1) + "%" : ""}  iters=${v.iters || "-"}`,
        );
    }
    const scores = rows
      .map((r) => perEngine[e.id][r.id])
      .filter((v) => v && v.score > 0)
      .map((v) => v.score);
    if (scores.length > 1)
      console.log(
        `  ${"geomean".padEnd(idW)}  ${geomean(scores).toFixed(1).padStart(numW)}`,
      );
  }

  if (engines.length > 1) {
    console.log(`\n[ratio ${engines[1].id}/${engines[0].id}]`);
    const ref = engines[0].id;
    let ratios = [];
    for (const r of rows) {
      const a = perEngine[ref][r.id],
        b = perEngine[engines[1].id][r.id];
      const m = rowMetric(r, a || {});
      const av = a && a[m],
        bv = b && b[m];
      if (av > 0 && bv > 0) {
        const r0 = bv / av;
        ratios.push({ id: r.id, ratio: r0 });
        console.log(`  ${r.id.padEnd(40)}  ${r0.toFixed(3)}x`);
      }
    }
    if (ratios.length)
      console.log(
        `  ${"geomean".padEnd(40)}  ${geomean(ratios.map((r) => r.ratio)).toFixed(3)}x`,
      );
  }

  if (memOn) {
    console.log(`\n[memory]`);
    for (const e of engines) {
      const first = rows
        .map((r) => perEngine[e.id][r.id])
        .find((v) => v && v.mem);
      if (!first) continue;
      const m = first.mem;
      console.log(
        `  ${e.id.padEnd(10)}  malloc=${(m.mallocSize / 1024).toFixed(0)}KB  obj=${m.objCount}  prop=${m.propCount}  shape=${m.shapeCount}  str=${m.strCount}  atom=${m.atomCount}`,
      );
    }
  }

  if (args.save) {
    const out = {
      rows: [],
      engines: engines.map((e) => ({ id: e.id, bin: e.bin })),
    };
    for (const r of rows) {
      const o = {
        id: r.id,
        suite: r.suite,
        name: r.name,
        pinned_iters: undefined,
      };
      for (const e of engines) {
        const v = perEngine[e.id][r.id] || {};
        o[e.id] = { ns: v.ns, ms: v.ms, score: v.score, iters: v.iters };
        if (v.iters) o.pinned_iters = v.iters;
      }
      out.rows.push(o);
    }
    const p =
      typeof args.save === "string" ? args.save : join(HERE, "baseline.json");
    writeFileSync(p, JSON.stringify(out, null, 2));
    console.error(`\nbaseline written: ${p}`);
  }

  if (args.against) {
    const p =
      typeof args.against === "string"
        ? args.against
        : join(HERE, "baseline.json");
    if (!baseline) fail(`baseline ${p} not found`);
    let regressions = 0;
    for (const r of rows) {
      for (const e of engines) {
        const b = (baseline.rows || []).find((br) => br.id === r.id);
        if (!b) continue;
        const cur = perEngine[e.id][r.id];
        const m = rowMetric(r, cur || {});
        const bMetric =
          m === "score"
            ? (b[e.id] || {}).score
            : m === "ms"
              ? (b[e.id] || {}).ms
              : (b[e.id] || {}).ns;
        const curMetricVal =
          m === "score" ? cur.score : m === "ms" ? cur.ms : cur.ns;
        if (bMetric > 0 && curMetricVal > 0) {
          const r0 = curMetricVal / bMetric;
          if (m === "score" ? r0 < 0.97 : r0 > 1.05) {
            console.error(
              `REGRESS ${r.id} on ${e.id}: ${bMetric.toFixed(2)} -> ${curMetricVal.toFixed(2)} (${r0.toFixed(3)}x)`,
            );
            regressions++;
          }
        }
      }
    }
    if (regressions > 0) {
      console.error(`${regressions} regression(s)`);
      process.exit(1);
    }
    console.error(`no regressions (${p})`);
  }
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
