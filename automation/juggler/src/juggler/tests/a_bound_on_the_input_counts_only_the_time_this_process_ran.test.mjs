// RULE: the bound of a wait on the page's input counts the seconds the parent process ran. A time its thread was stopped says nothing of the page.
//
// With several browsers on one Windows machine the parent's main thread stood still for 14 s (run 51611016714): the timer of the bound and the
// ack waited in the same queue, the timer was served first and a click that was delivered was reported lost.
//
// This test takes the real `_awaitBounded` out of PageHandler.js and moves its clock and its timers by hand.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8').replace(/\r\n/g, '\n');
const handlerSource = source.slice(source.indexOf('export class PageHandler'));

function methodText(header) {
  const at = handlerSource.indexOf('\n  ' + header);
  assert.ok(at >= 0, header + ' is a method of PageHandler');
  const open = handlerSource.indexOf('{\n', handlerSource.indexOf(') {', at));
  return handlerSource.slice(at, handlerSource.indexOf('\n  }\n', open) + 4);
}

const settle = () => new Promise(resolve => setImmediate(resolve));

// A handler on a clock and timers of its own. `serve()` runs the timer that is due: the clock is at its instant, or later when the thread was stopped.
function page() {
  const listeners = new Map();
  const world = {now: 0, timers: [], served: 0};
  const make = new Function('helper', 'PageTarget', 'setTimeout', 'clearTimeout', 'ChromeUtils',
      'return {\n' + methodText('async _awaitBounded(') + ',\n' + methodText('async dispose(') + '\n};');
  const h = make(
      {on: (target, event, fn) => { listeners.set(event, fn); return event; }, removeListeners: offs => offs.forEach(e => listeners.delete(e))},
      {Events: {DialogOpened: 'dialog'}},
      (fn, ms) => { const t = {fn, due: world.now + ms}; world.timers.push(t); return t; },
      t => { world.timers = world.timers.filter(other => other !== t); },
      {now: () => world.now});
  const nothing = {clear() {}, dispose() {}};
  Object.assign(h, {
    _repliesHeld: new Set(),
    _pageTarget: {dialogs: () => []},
    _frameLifecycle: nothing, _frameEventsBeforeFrame: nothing, _workers: new Map(), _workersNotToldYet: nothing,
    _contentPage: nothing, _hitWaiters: nothing, _landingVerdicts: nothing, _pendingEventWatchers: [],
    _dropPopupWatch() {}, _eventListeners: [],
  });
  const serve = (stopped = 0) => {
    const t = world.timers.shift();
    assert.ok(t, 'a turn is armed');
    world.now = Math.max(world.now, t.due) + stopped;
    world.served++;
    t.fn();
  };
  return {h, world, serve, dialog: () => listeners.get('dialog')()};
}

const watch = promise => {
  const state = {done: false};
  state.wait = promise.then(value => { state.done = true; state.value = value; }, error => { state.done = true; state.error = error; });
  return state;
};

test('the parent stopped 40 s at the start of the wait, the ack queued behind the timer: the input is done', async () => {
  const {h, serve} = page();
  let ack;
  const state = watch(h._awaitBounded(new Promise(resolve => { ack = resolve; }), 'mouse event 1'));
  serve(40000);              // the thread wakes: the timer is served first
  ack();                     // and the ack, which was queued behind it, right after
  await state.wait;
  assert.equal(state.error, undefined);
  assert.equal(state.value, 'done');
});

test('no ack and a parent that runs: the wait ends after 30 turns of 1 s with the same words', async () => {
  const {h, world, serve} = page();
  const state = watch(h._awaitBounded(new Promise(() => {}), 'mouse event 1'));
  for (let turn = 1; turn < 30; turn++)
    serve();
  await settle();
  assert.equal(state.done, false, '29 s');
  serve();
  await state.wait;
  assert.equal(state.error.message, 'the page did not handle mouse event 1 within 30 s');
  assert.equal(world.now, 30000);
  assert.equal(world.timers.length, 0, 'nothing is left armed');
});

test('a stop in the middle neither shortens nor lengthens the turns that count', async () => {
  const {h, world, serve} = page();
  const state = watch(h._awaitBounded(new Promise(() => {}), 'mouse event 1'));
  for (let turn = 1; turn <= 10; turn++)
    serve();
  serve(14200);              // this turn does not count
  for (let turn = 1; turn < 20; turn++)
    serve();
  await settle();
  assert.equal(state.done, false, '29 turns have counted');
  serve();
  await state.wait;
  assert.ok(state.error, 'the 30th counted turn ends it');
  assert.equal(world.served, 31);
});

test('a turn late by less than 2 s in all counts', async () => {
  const {h, serve} = page();
  const state = watch(h._awaitBounded(new Promise(() => {}), 'x', {throwOnExpiry: false}));
  for (let turn = 1; turn <= 5; turn++)
    serve(999);
  await state.wait;
  assert.equal(state.value, 'expired');
});

test('a dialog and a closed page end the wait as before, and stop the turn in force', async () => {
  const dialog = page();
  const asked = watch(dialog.h._awaitBounded(new Promise(() => {}), 'x'));
  dialog.serve();
  dialog.dialog();
  await asked.wait;
  assert.equal(asked.value, 'dialog');
  assert.equal(dialog.world.timers.length, 0, 'the second turn is cleared');

  const closed = page();
  const waiting = watch(closed.h._awaitBounded(new Promise(() => {}), 'x'));
  closed.serve();
  await closed.h.dispose();
  await waiting.wait;
  assert.equal(waiting.value, 'closed');
  assert.equal(closed.world.timers.length, 0);
});
