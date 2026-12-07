// An entry that renders one line per engine-visible behaviour, so the same
// end-to-end test can read and compare them under QuickJS and Hermes. Every
// check is pure output: identical lines mean the engines agree.
import React, { useEffect, useState } from 'react';
import { AppRegistry, Platform, ScrollView, Text } from 'react-native';
import { name as appName } from '../../app.json';

const when = Date.UTC(2024, 0, 15, 13, 45, 30);

function run(fn) {
  try {
    const value = fn();
    return typeof value === 'string' ? value : JSON.stringify(value);
  } catch (e) {
    return `throws ${e && e.name}`;
  }
}

const syncChecks = {
  'engine.name': () => Platform.constants.jsEngine?.name ?? 'unknown',
  'intl.present': () => typeof Intl,
  'dtf.en-US': () =>
    new Intl.DateTimeFormat('en-US', {
      dateStyle: 'full',
      timeStyle: 'long',
      timeZone: 'UTC',
    }).format(when),
  'dtf.de-DE': () =>
    new Intl.DateTimeFormat('de-DE', {
      year: 'numeric',
      month: 'long',
      day: 'numeric',
      timeZone: 'Europe/Berlin',
    }).format(when),
  'dtf.ja-JP': () =>
    new Intl.DateTimeFormat('ja-JP', {
      dateStyle: 'medium',
      timeZone: 'Asia/Tokyo',
    }).format(when),
  'dtf.parts': () =>
    new Intl.DateTimeFormat('en-GB', { hour: '2-digit', minute: '2-digit', timeZone: 'UTC' })
      .formatToParts(when)
      .map(p => p.type)
      .join(','),
  'dtf.resolvedTz': () =>
    new Intl.DateTimeFormat('en-US', { timeZone: 'America/New_York' }).resolvedOptions()
      .timeZone,
  'date.toLocaleDateString': () =>
    new Date(when).toLocaleDateString('en-US', { timeZone: 'UTC' }),
  'nf.currency': () =>
    new Intl.NumberFormat('en-US', { style: 'currency', currency: 'EUR' }).format(1234.5),
  'nf.de': () => new Intl.NumberFormat('de-DE').format(1234567.891),
  'nf.compact': () =>
    new Intl.NumberFormat('en', { notation: 'compact' }).format(1234567),
  'nf.percent': () =>
    new Intl.NumberFormat('en', { style: 'percent', maximumFractionDigits: 1 }).format(0.1234),
  'nf.unit': () =>
    new Intl.NumberFormat('en', { style: 'unit', unit: 'kilometer-per-hour' }).format(88),
  'nf.parts': () =>
    new Intl.NumberFormat('en-US', { style: 'currency', currency: 'USD' })
      .formatToParts(-1234.5)
      .map(p => p.type)
      .join(','),
  'number.toLocaleString': () => (1234567.891).toLocaleString('en-IN'),
  'collator.sort': () =>
    ['ä', 'a', 'z', 'Z', 'b'].sort(new Intl.Collator('de').compare).join(''),
  'collator.numeric': () =>
    ['10', '9', '2'].sort(new Intl.Collator('en', { numeric: true }).compare).join(','),
  'string.localeCompare': () => 'a'.localeCompare('B'),
  'plural.en': () =>
    [0, 1, 2, 5].map(n => new Intl.PluralRules('en').select(n)).join(','),
  'plural.ordinal': () =>
    [1, 2, 3, 4].map(n => new Intl.PluralRules('en', { type: 'ordinal' }).select(n)).join(','),
  'rtf.en': () => new Intl.RelativeTimeFormat('en', { numeric: 'auto' }).format(-1, 'day'),
  'listformat.en': () =>
    new Intl.ListFormat('en', { type: 'conjunction' }).format(['a', 'b', 'c']),
  'displaynames.region': () =>
    new Intl.DisplayNames(['en'], { type: 'region' }).of('DE'),
  'segmenter.words': () =>
    [...new Intl.Segmenter('en', { granularity: 'word' }).segment('Hello, world!')]
      .filter(s => s.isWordLike)
      .map(s => s.segment)
      .join('|'),
  'locale.maximize': () => new Intl.Locale('zh').maximize().toString(),
  'getCanonicalLocales': () => Intl.getCanonicalLocales(['EN-us', 'zh-hant-tw']),
  'toLocaleUpperCase.tr': () => 'istanbul'.toLocaleUpperCase('tr'),
  'textencoder': () => Array.from(new TextEncoder().encode('héllo €')).join(','),
  'textdecoder': () =>
    new TextDecoder().decode(new Uint8Array([0xe2, 0x82, 0xac, 0x41])),
  'regexp.named': () => '2024-01-15'.replace(/(?<y>\d+)-(?<m>\d+)-(?<d>\d+)/u, '$<d>/$<m>/$<y>'),
  'regexp.lookbehind': () => 'price: $42'.match(/(?<=\$)\d+/)[0],
  'array.findLast': () => [1, 2, 3, 4].findLast(n => n % 2 === 1),
  'array.toSorted': () => [3, 1, 2].toSorted(),
  'object.groupBy': () => Object.groupBy([1, 2, 3], n => (n % 2 ? 'odd' : 'even')),
  'object.fromEntries': () => Object.fromEntries([['a', 1]]),
  'string.replaceAll': () => 'a-b-c'.replaceAll('-', '+'),
  'string.at': () => 'abc'.at(-1),
  'bigint': () => (2n ** 64n).toString(),
  'json': () => JSON.stringify({ a: [1, { b: undefined, c: null }], d: 'é' }),
  'typeof.WeakRef': () => typeof WeakRef,
  'typeof.FinalizationRegistry': () => typeof FinalizationRegistry,
  'typeof.Proxy': () => typeof Proxy,
  'typeof.SharedArrayBuffer': () => typeof SharedArrayBuffer,
  'typeof.queueMicrotask': () => typeof queueMicrotask,
  'typeof.setImmediate': () => typeof setImmediate,
  'typeof.structuredClone': () => typeof structuredClone,
  'typeof.fetch': () => typeof fetch,
  'typeof.URL': () => typeof URL,
  'typeof.AbortController': () => typeof AbortController,
  'typeof.performance.now': () => typeof performance?.now,
  'typeof.nativeFabricUIManager': () => typeof nativeFabricUIManager,
  'math': () => [Math.hypot(3, 4), Math.cbrt(27), Math.sign(-3), 0.1 + 0.2],
  'date.parse': () => Date.parse('2024-01-15T13:45:30.000Z'),
  'date.toISOString': () => new Date(when).toISOString(),
  'error.cause': () => new Error('x', { cause: 'y' }).cause,
  'class.private': () => {
    class A {
      #x = 1;
      static #y = 2;
      get x() {
        return this.#x + A.#y;
      }
    }
    return new A().x;
  },
  'symbol.description': () => Symbol('d').description,
  'generator': () => {
    function* g() {
      yield 1;
      yield 2;
    }
    return [...g()];
  },
  'function.toString': () => typeof (() => 1).toString(),
};

function asyncChecks(report) {
  const order = [];
  Promise.resolve().then(() => order.push('promise'));
  queueMicrotask(() => order.push('microtask'));
  setTimeout(() => {
    order.push('timeout');
    report('event.order', order.join(','));
  }, 0);
  order.push('sync');
  (async () => {
    const v = await Promise.all([1, Promise.resolve(2), new Promise(r => setTimeout(() => r(3), 10))]);
    report('promise.all', v.join(','));
  })();
  Promise.allSettled([Promise.reject(new Error('e')), 1]).then(r =>
    report('promise.allSettled', r.map(x => x.status).join(',')),
  );
  Promise.any([Promise.reject(1), Promise.resolve(2)]).then(v => report('promise.any', String(v)));
}

// Work in the shape React Native code does a lot of: style objects copied and
// merged per frame, filtered lists, string keys, Map lookups and reductions.
// Deterministic: the checksum is part of the probe, the time is not.
function styleWorkload() {
  const styles = [];
  for (let i = 0; i < 200; i++) {
    styles.push({ width: i, height: i * 2, margin: i % 7, color: '#' + ((i * 1234567) % 0xffffff).toString(16) });
  }
  const cache = new Map();
  let checksum = 0;
  for (let frame = 0; frame < 300; frame++) {
    const items = styles.map((s, i) => ({ ...s, key: 'item-' + i, flex: (i + frame) % 3 }));
    const visible = items.filter(it => it.flex !== 0);
    for (const it of visible) {
      let entry = cache.get(it.key);
      if (entry === undefined) {
        entry = { hits: 0 };
        cache.set(it.key, entry);
      }
      entry.hits++;
      checksum = (checksum * 31 + it.width * it.flex + it.margin) | 0;
    }
    checksum ^= visible.reduce((sum, it) => sum + it.height, 0);
  }
  return checksum;
}

// Arithmetic over arrays, the shape of layout code: positions from widths,
// wrapped into rows. The cost is the bytecode itself, not allocation.
function layoutWorkload() {
  const n = 2000;
  const widths = new Array(n);
  const xs = new Array(n);
  for (let i = 0; i < n; i++) {
    widths[i] = ((i * 37) % 101) + 1;
    xs[i] = 0;
  }
  let checksum = 0;
  for (let pass = 0; pass < 200; pass++) {
    let x = 0;
    let row = 0;
    for (let i = 0; i < n; i++) {
      const w = widths[i] + (pass & 3);
      if (x + w > 4000) {
        x = 0;
        row++;
      }
      xs[i] = x;
      x += w;
      checksum = (checksum + xs[i] * 3 + w + row) | 0;
    }
  }
  return checksum;
}

// Runs each workload five times after the first render and reports the
// checksum and the fastest run, as `time.` lines no comparison reads.
function workloadChecks(report) {
  const workloads = { style: styleWorkload, layout: layoutWorkload };
  setTimeout(() => {
    for (const [name, workload] of Object.entries(workloads)) {
      let best = Infinity;
      let checksum;
      for (let run = 0; run < 5; run++) {
        const start = performance.now();
        checksum = workload();
        best = Math.min(best, performance.now() - start);
      }
      report(`work.${name}.checksum`, String(checksum));
      report(`time.work.${name}.ms`, best.toFixed(1));
    }
  }, 0);
}

function Probe() {
  const [results, setResults] = useState(() =>
    Object.entries(syncChecks).map(([key, fn]) => [key, run(fn)]),
  );
  useEffect(() => {
    const report = (key, value) =>
      setResults(r => [...r.filter(([k]) => k !== key), [key, value]]);
    asyncChecks(report);
    workloadChecks(report);
  }, []);
  return (
    <ScrollView>
      {results.map(([key, value]) => (
        <Text key={key} testID={`probe:${key}`}>
          {`${key} = ${value}`}
        </Text>
      ))}
    </ScrollView>
  );
}

AppRegistry.registerComponent(appName, () => Probe);
