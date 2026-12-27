// The touch screen of the browser is the declared machine's, against the sources the engine runs.
//
// The option hasTouch of a context used to turn on the touch events of a machine that declares no touch point: a page read
// `ontouchstart` with navigator.maxTouchPoints 0, a PC nobody has. And Page.dispatchTapEvent called a function Firefox no
// longer has. Now the option and the tap are refused on a machine without a touch screen, and no code turns touch on.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = name => fs.readFileSync(path.join(ROOT, name), 'utf8').replace(/\r\n/g, '\n');

// The source of a method, from its header to the brace that closes it.
function bodyOf(source, header) {
  const at = source.indexOf(header);
  assert.ok(at >= 0, header + ' is in the source');
  const open = source.indexOf('{', source.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + header);
}

// The two commands and the helper they call, on a machine that declares `points` touch points.
function machine(points) {
  const reads = [];
  const Services = { prefs: { getIntPref: (name, fallback) => { reads.push(name); return points ?? fallback; } } };
  const methods = [
    bodyOf(read('Helper.js'), 'requireTouchScreen('),
  ];
  const helper = new Function('Services', 'return {\n' + methods.join(',\n') + '\n};')(Services);
  const handlers = new Function('helper', 'nullToUndefined', 'return {\n' + [
    bodyOf(read('protocol/BrowserHandler.js'), "async ['Browser.setTouchOverride']("),
    bodyOf(read('protocol/PageHandler.js'), "async ['Page.dispatchTapEvent']("),
  ].join(',\n') + '\n};')(helper, value => value === null ? undefined : value);
  const sent = [];
  handlers._targetRegistry = { browserContextForId: () => ({ setTouchOverride: () => sent.push('override') }) };
  handlers._pageTarget = { activateAndRun: f => f() };
  handlers._contentPage = { send: command => sent.push(command) };
  return { handlers, reads, sent };
}

const option = (handlers, hasTouch) => handlers['Browser.setTouchOverride']({ browserContextId: 'c', hasTouch });
const tap = handlers => handlers['Page.dispatchTapEvent']({ x: 1, y: 1, modifiers: 0 });

test('on a machine without a touch screen the option hasTouch and a tap are refused, and say what to do', async () => {
  for (const points of [0, undefined]) {
    const { handlers, reads, sent } = machine(points);
    for (const command of [() => option(handlers, true), () => tap(handlers)])
      await assert.rejects(command(), /declares a PC without a touch screen: use click\(\)/);
    assert.ok(reads.every(name => name === 'dom.maxtouchpoints.testing.value'), 'the declared machine decides');
    assert.deepEqual(sent, []);
  }
});

test('hasTouch false, absent or null is no error and changes nothing', async () => {
  const { handlers, sent } = machine(0);
  for (const hasTouch of [false, undefined, null])
    await option(handlers, hasTouch);
  assert.deepEqual(sent, []);
});

test('on a machine with a touch screen hasTouch changes nothing, and a tap says it is not implemented', async () => {
  const { handlers, sent } = machine(10);
  await option(handlers, true);
  await assert.rejects(tap(handlers), /tap is not implemented/);
  assert.deepEqual(sent, []);
});

test('no code of Juggler turns the touch events on, and none calls the function Firefox no longer has', () => {
  for (const name of ['TargetRegistry.js', 'content/PageAgent.js', 'protocol/PageHandler.js'])
    assert.doesNotMatch(read(name), /touchEventsOverride|sendTouchEvent/, name);
});
