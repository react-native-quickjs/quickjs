// Reads every line the engine probe (engine-probe.js) renders and writes them
// to desktop/build/engine-probe-<engine>.txt, where two engines' runs can be
// compared. Run with RN_GPUI_TEST_ENTRY_FILE=desktop/e2e/engine-probe.js.
import fs from 'node:fs';
import path from 'node:path';
import { afterAll, beforeAll, expect, test } from 'vitest';
import { launchApp, type DesktopApp } from '@react-native-gpui/testing';

const entry = process.env.RN_GPUI_TEST_ENTRY_FILE ?? '';
const enabled = entry.endsWith('engine-probe.js');

let app: DesktopApp;
beforeAll(async () => {
  if (enabled) app = await launchApp({ disableAnimations: true });
  // A virtual X server (Xvfb) has no physical pointer devices; GPUI reports that
  // as an error that says nothing about the app.
  app?.allowErrors(/Found no xinput mouse pointers/);
});
afterAll(() => app?.close());

function texts(node: unknown, out: string[] = []): string[] {
  if (node && typeof node === 'object') {
    const n = node as Record<string, unknown>;
    for (const key of ['text', 'textContent']) {
      if (typeof n[key] === 'string' && (n[key] as string).includes(' = ')) {
        out.push(n[key] as string);
      }
    }
    if (Array.isArray(n.paragraphFragments)) {
      const line = (n.paragraphFragments as { text: string }[]).map(f => f.text).join('');
      if (line.includes(' = ')) out.push(line);
    }
    for (const child of (n.children as unknown[]) ?? []) texts(child, out);
  }
  return out;
}

test.runIf(enabled)('records the engine probe', async () => {
  await app.waitForIdle();
  await app.getByTestId('probe:promise.all').waitFor?.();
  await app.getByTestId('probe:time.work.layout.ms').waitFor?.();
  await app.waitForIdle();
  const lines = [...new Set(texts(await app.tree()))].sort();
  expect(lines.length).toBeGreaterThan(40);
  // The QuickJS modules the app depends on are installed before app code runs:
  // a registry the linker dropped leaves Intl and TextEncoder undefined.
  expect(lines).toContain('intl.present = object');
  expect(lines).toContain('string.localeCompare = -1');
  expect(lines).toContain('textdecoder = €A');
  const engine = lines.find(l => l.startsWith('engine.name = '))?.slice(14) ?? 'unknown';
  const out = path.join(process.env.RN_GPUI_TEST_PROJECT ?? '.', 'desktop/build');
  fs.mkdirSync(out, { recursive: true });
  // Timings vary run to run: they go to their own file, so the probe file
  // compares exactly between engines and builds.
  const timings = lines.filter(l => l.startsWith('time.'));
  fs.writeFileSync(
    path.join(out, `engine-probe-${engine}.txt`),
    lines.filter(l => !l.startsWith('time.')).join('\n') + '\n',
  );
  fs.writeFileSync(path.join(out, `engine-probe-${engine}.timings.txt`), timings.join('\n') + '\n');
});
