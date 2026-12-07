// "aot.include" / "aot.exclude": which of the app's modules the AOT unit may
// compile. A function belongs to the module its first character maps to in the
// bundle's source map.
//
// A rule is an npm package name (`react`, `@scope/pkg`), which matches the
// package's files at any depth of node_modules, or a path glob relative to the
// app root (`src/core/**`, `src/*.ts`): `**` crosses directories, `*` and `?`
// do not. No include list: every module may be compiled. An include list: only
// modules it matches. An exclude match always wins.
'use strict';

const fs = require('node:fs');
const path = require('node:path');

function moduleRules(aot) {
  if (!aot.include && !aot.exclude) return null;
  return { include: aot.include ?? null, exclude: aot.exclude ?? [] };
}

function isPackageName(rule) {
  return /^(@[^/*?]+\/)?[^/*?@][^/*?]*$/u.test(rule);
}

function globToRegExp(glob) {
  let out = '';
  for (let i = 0; i < glob.length; i++) {
    const c = glob[i];
    if (c === '*' && glob[i + 1] === '*') {
      // `**/` also matches no directory at all.
      if (glob[i + 2] === '/') {
        out += '(?:.*/)?';
        i += 2;
      } else {
        out += '.*';
        i += 1;
      }
    } else if (c === '*') out += '[^/]*';
    else if (c === '?') out += '[^/]';
    else out += c.replace(/[.+^${}()|[\]\\]/gu, '\\$&');
  }
  return new RegExp(`^${out}$`, 'u');
}

function ruleMatcher(rule) {
  if (isPackageName(rule)) {
    const needle = `node_modules/${rule}/`;
    return file => `/${file}`.includes(`/${needle}`);
  }
  const re = globToRegExp(rule.replace(/^\.\//u, ''));
  return file => re.test(file);
}

function compileRules(rules) {
  return {
    include: rules.include ? rules.include.map(ruleMatcher) : null,
    exclude: rules.exclude.map(ruleMatcher),
  };
}

function allowed(compiled, file) {
  if (file === null) return compiled.include === null;
  if (compiled.exclude.some(m => m(file))) return false;
  return compiled.include === null || compiled.include.some(m => m(file));
}

const BASE64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const BASE64_VALUE = new Map([...BASE64].map((c, i) => [c, i]));

// The source map's segments per generated line: [column, source index] pairs,
// in column order (a source map v3 "mappings" string).
function decodeMappings(mappings) {
  const lines = [];
  let source = 0;
  for (const line of mappings.split(';')) {
    const segments = [];
    let column = 0;
    for (const segment of line.split(',')) {
      if (segment === '') continue;
      const fields = [];
      let value = 0;
      let shift = 0;
      for (const c of segment) {
        const digit = BASE64_VALUE.get(c);
        if (digit === undefined) throw new Error(`invalid source map character "${c}"`);
        value += (digit & 31) << shift;
        if (digit & 32) shift += 5;
        else {
          fields.push(value & 1 ? -(value >>> 1) : value >>> 1);
          value = 0;
          shift = 0;
        }
      }
      column += fields[0];
      if (fields.length >= 4) {
        source += fields[1];
        segments.push([column, source]);
      } else {
        segments.push([column, -1]);
      }
    }
    lines.push(segments);
  }
  return lines;
}

// The source file of a generated position (line 1-based, column 0-based), as
// a path relative to `projectRoot` with forward slashes, or null.
function sourceAt(lines, sources, line, column) {
  const segments = lines[line - 1];
  if (!segments) return null;
  let lo = 0;
  let hi = segments.length - 1;
  let found = -1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (segments[mid][0] <= column) {
      found = mid;
      lo = mid + 1;
    } else hi = mid - 1;
  }
  if (found < 0 || segments[found][1] < 0) return null;
  return sources[segments[found][1]];
}

// `functions`: qjsaot --list-functions output (`<digest> <line> <col> ...`).
// `sourceMap`: path of the bundle's source map. Returns the digests allowed,
// and per module file the number of functions allowed in it.
function selectByModule({ functions, sourceMap, projectRoot, rules }) {
  const map = JSON.parse(fs.readFileSync(sourceMap, 'utf8'));
  if (map.sections) throw new Error(`${sourceMap}: indexed source maps are not supported`);
  const root = map.sourceRoot ?? '';
  const sources = map.sources.map(s => {
    const absolute = path.resolve(projectRoot, root, s);
    return path.relative(projectRoot, absolute).split(path.sep).join('/');
  });
  const lines = decodeMappings(map.mappings);
  const compiled = compileRules(rules);
  const digests = [];
  const byModule = new Map();
  for (const entry of functions.split('\n')) {
    const [digest, line, column] = entry.split(' ');
    if (!digest) continue;
    const file = sourceAt(lines, sources, Number(line), Number(column));
    if (!allowed(compiled, file)) continue;
    digests.push(digest);
    byModule.set(file, (byModule.get(file) ?? 0) + 1);
  }
  return { digests, byModule };
}

module.exports = { moduleRules, selectByModule, compileRules, allowed, decodeMappings, sourceAt };
