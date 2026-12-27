// RULE: the time of a wait that confirms an input only tells a lost input from a page that answers: it is the time a client gives an action by default, 30 s, never a guess at how fast a page is.
//
// It was 5 s. With thirty pages opened at once on four cores the answer to a mouse event took up to 3.4 s, and one click of them went past 5 s: the click failed ("the page did not handle mouse
// event 156 within 5 s") on a page that was only slow, where Playwright waits for the timeout of the action. A wait that only delays an input keeps its 5 s: at the bound the input goes.
//
// This test takes the real `_awaitBounded` and its callers out of PageHandler.js.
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
  const timers = [];
  const make = new Function('helper', 'PageTarget', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler', 'ChromeUtils', 'return {\n' +
      ['async _awaitBounded(', 'async _awaitInputHandled(', 'async _holdReleaseForItsPress('].map(methodText).join(',\n') + '\n};');
  const h = make({on: () => ({}), removeListeners() {}}, {Events: {DialogOpened: 'dialog'}},
      (fn, ms) => timers.push({fn, ms}) - 1, id => { timers[id].cleared = true; }, () => {}, () => {}, {now: () => 0});
  Object.assign(h, {
    _pageTarget: {dialogs: () => []},
    _handledByTheBrowserWindow: () => false, _waitForPopupOfPress: async () => {},
    _contentChannel: {armedEntry: () => undefined, takeArmed() {}},
    _landingVerdict: () => 'a verdict',
  });
  // Fires the turn of 1 s in force, `count` times over: on a clock that stands still each one is a second this process ran.
  const run = count => {
    for (let turn = 0; turn < count; turn++) {
      const last = timers[timers.length - 1];
      assert.equal(last.ms, 1000);
      last.fn();
    }
  };
  return {h, timers, run};
}

test('a mouse event the page answers late is handled: nothing ends its wait before 30 s', async () => {
  const {h, timers, run} = page();
  let answer;
  h._whenInputHit = () => new Promise(resolve => { answer = resolve; });
  const handled = h._awaitInputHandled(156, 'mousedown', undefined);
  run(29);
  answer();
  assert.equal(await handled, 'a verdict');
  assert.equal(timers[timers.length - 1].cleared, true);
});

test('a mouse event nothing answers is an error that says how long it waited', async () => {
  const {h, timers, run} = page();
  h._whenInputHit = () => new Promise(() => {});
  const handled = h._awaitInputHandled(156, 'mousedown', undefined);
  run(30);
  assert.equal(timers.length, 30, 'no turn after the last one');
  await assert.rejects(handled, /^Error: the page did not handle mouse event 156 within 30 s$/);
});

test('the wheel confirms its event with the same wait', () => {
  assert.match(handlerSource, /await this\._awaitBounded\(deliveredP, 'the wheel event'\);/);
});

test('a wait that only delays an input lasts 5 s and lets it go', async () => {
  const {h, timers, run} = page();
  const waited = h._awaitBounded(new Promise(() => {}), 'the first paint of the document', {throwOnExpiry: false});
  run(5);
  assert.equal(timers.length, 5, 'no turn after the last one');
  assert.equal(await waited, 'expired');
  const release = h._holdReleaseForItsPress({handled: new Promise(() => {})});
  run(5);
  assert.equal(timers.length, 10);
  await release;
});
