// RULE: a wait on the page's input ends when the page closes, and reads nothing from it.
//
// A click that closes its own page (window.close(), a link that replaces the tab) gets no ack: the process that would
// send it is gone. The wait ended only at its bound, 5 s later, with an error for an input that had arrived.
//
// This test takes the real `_awaitBounded`, `_awaitInputHandled` and `dispose` out of PageHandler.js.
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

function page() {
  const helper = {on: () => ({}), removeListeners: () => {}};
  const PageTarget = {Events: {DialogOpened: 'dialog'}};
  const make = new Function('helper', 'PageTarget', 'ChromeUtils', 'return {\n' +
      ['async _awaitBounded(', 'async _awaitInputHandled(', 'async dispose('].map(methodText).join(',\n') + '\n};');
  const h = make(helper, PageTarget, {now: () => performance.now()});
  const nothing = {clear() {}, dispose() {}};
  Object.assign(h, {
    _repliesHeld: new Set(),
    _pageTarget: {dialogs: () => []},
    _frameLifecycle: nothing, _frameEventsBeforeFrame: nothing, _workers: new Map(), _workersNotToldYet: nothing,
    _contentPage: nothing, _hitWaiters: nothing, _landingVerdicts: nothing, _pendingEventWatchers: [],
    _dropPopupWatch() {}, _eventListeners: [],
    _handledByTheBrowserWindow: () => false, _whenInputHit: () => new Promise(() => {}),
    _contentChannel: {armedEntry: () => undefined, takeArmed() {}},
    _landingVerdict: () => 'a verdict',
  });
  return h;
}

const soon = promise => Promise.race([promise, new Promise(r => setTimeout(() => r('still waiting'), 200).unref())]);

test('a wait in flight ends when the page closes', async () => {
  const h = page();
  const waiting = h._awaitBounded(new Promise(() => {}), 'mouse event 1');
  await h.dispose();
  assert.equal(await soon(waiting), 'closed');
  assert.equal(h._closeWaiters.size, 0, 'nothing is left of the wait');
});

test('a wait that begins on a closed page does not begin', async () => {
  const h = page();
  await h.dispose();
  assert.equal(await soon(h._awaitBounded(new Promise(() => {}), 'mouse event 1')), 'closed');
});

test('an input of a page that closed has no landing verdict', async () => {
  const h = page();
  const handled = h._awaitInputHandled(1, 'mousedown', 'token');
  await h.dispose();
  assert.equal(await soon(handled), null);
});

test('a wait that ends by itself leaves nothing behind', async () => {
  const h = page();
  assert.equal(await h._awaitBounded(Promise.resolve(), 'mouse event 1'), 'done');
  assert.equal(h._closeWaiters.size, 0);
});
