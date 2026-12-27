// A command that brings another window of the client to the front acts only once that window says "activate".
// window.focus() only asks: the activation arrives later, and a key sent in between reached a document without the
// focus, which a person's key never does.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const registry = fs.readFileSync(
    path.join(path.dirname(fileURLToPath(import.meta.url)), '..', 'TargetRegistry.js'), 'utf8').replace(/\r\n/g, '\n');

function methodText(source, head) {
  const at = source.indexOf('\n  ' + head);
  assert.ok(at >= 0, head + ' is a method');
  const parameters = source.indexOf(') {\n', at);
  let depth = 0;
  for (let i = source.indexOf('{', parameters); i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + head);
}

const helperSource = fs.readFileSync(
    path.join(path.dirname(fileURLToPath(import.meta.url)), '..', 'Helper.js'), 'utf8').replace(/\r\n/g, '\n');
// Code without the wait has neither the bound nor awaitFirst: its command still runs here, and fails on what it does.
const bound = Number(/const ACTIVATION_WAIT_MS = (\d+);/.exec(registry)?.[1]);
const awaitFirst = helperSource.includes('\n  awaitFirst(') ? methodText(helperSource, 'awaitFirst(') : '';

// A target whose window is activated by the caller of the test, as the system does: focus() asks and nothing more.
// The wait is the real one of Helper.js, on a clock the test moves.
function setup(front) {
  const listeners = new Map();
  const timers = new Map();
  let clock = 0, nextTimer = 0;
  const setTimeout = (fn, ms) => { timers.set(++nextTimer, {fn, at: clock + ms}); return nextTimer; };
  const clearTimeout = id => timers.delete(id);
  const window = {
    focus: () => {},
    addEventListener: (name, fn, options) => {
      const set = listeners.get(name) || listeners.set(name, new Set()).get(name);
      if (!options?.once) return set.add(fn);
      const once = () => { set.delete(once); fn(); };
      set.add(once);
    },
    removeEventListener: (name, fn) => listeners.get(name)?.delete(fn),
  };
  const world = {front: front === 'own' ? window : front === 'other' ? {} : null, logged: []};
  const Services = {focus: {get activeWindow() { return world.front; }}};
  const helper = new Function('setTimeout', 'clearTimeout',
      'return {\n' + awaitFirst + '\n};')(setTimeout, clearTimeout);
  const target = new Function('Services', 'helper', 'dump',
      'let lastPageActivatedByClient = null;\nlet globalTabAndWindowActivationChain = Promise.resolve();\n' +
      `const ACTIVATION_WAIT_MS = ${bound};\nconst windowsThatSayNoActivation = new WeakSet();\n` +
      'return {\n' + methodText(registry, 'async activateAndRun(') + '\n};')(Services, helper, line => world.logged.push(line));
  const tab = {linkedBrowser: {documentGlobal: window}};
  window.gBrowser = {selectedTab: tab};
  target._tab = tab;
  target._window = window;
  const left = () => [...listeners.values()].reduce((sum, set) => sum + set.size, 0) + timers.size;
  return {
    target, world, left,
    activate: () => { world.front = window; for (const fn of [...listeners.get('activate')]) fn(); },
    pass: ms => { clock += ms; for (const [id, t] of [...timers]) if (t.at <= clock) { timers.delete(id); t.fn(); } },
  };
}

const turns = () => new Promise(resolve => setImmediate(resolve));

test('the command waits for the activation of its window and leaves nothing listening', async () => {
  const w = setup('other');
  let ran = false;
  const done = w.target.activateAndRun(() => { ran = true; });
  await turns();
  assert.equal(ran, false, 'the command ran before the window was in front');
  w.activate();
  await done;
  assert.equal(ran, true);
  assert.equal(w.left(), 0);
  assert.deepEqual(w.world.logged, []);
});

test('an activation that never comes holds the command until the bound, and the next command does not wait', async () => {
  const w = setup('other');
  let ran = 0;
  const done = w.target.activateAndRun(() => { ran++; });
  await turns();
  w.pass(bound - 1);
  await turns();
  assert.equal(ran, 0, 'the command ran before the bound');
  w.pass(1);
  await done;
  assert.equal(ran, 1);
  assert.equal(w.world.logged.length, 1);
  // Only the listener for a late "activate" is left.
  assert.equal(w.left(), 1);
  await w.target.activateAndRun(() => { ran++; });
  assert.equal(ran, 2);
  assert.equal(w.left(), 1);
  assert.equal(w.world.logged.length, 1);
});

test('an activation that comes after the bound puts the wait back', async () => {
  const w = setup('other');
  const first = w.target.activateAndRun(() => {});
  await turns();
  w.pass(bound);
  await first;
  w.activate();
  assert.equal(w.left(), 0);
  w.world.front = {};
  let ran = false;
  const done = w.target.activateAndRun(() => { ran = true; });
  await turns();
  assert.equal(ran, false, 'the command ran before the window was in front');
  w.activate();
  await done;
  assert.equal(ran, true);
  assert.equal(w.left(), 0);
});

for (const front of ['own', 'none']) {
  test(`with ${front === 'own' ? 'its window already' : 'no window'} in front nothing is awaited`, async () => {
    const w = setup(front);
    let ran = false;
    await w.target.activateAndRun(() => { ran = true; });
    assert.equal(ran, true);
    assert.equal(w.left(), 0);
  });
}
