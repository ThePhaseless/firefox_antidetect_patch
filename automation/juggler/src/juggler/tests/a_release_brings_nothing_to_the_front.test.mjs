// RULE: a release does not bring its page to the front when the gesture itself put something else there: a popup that
// the press opened stays in front, and the page that opened it gets no focus back. A key let go behind the popup makes
// no event in that page; its text input processor lets a modifier go, so the next key is not typed with it. When the
// client has brought another page to the front since the gesture began (two pages driven together), the release brings
// its own page back and reaches it, as every other command does.
//
// The methods are the real ones, taken out of TargetRegistry.js, PageHandler.js and PageAgent.js, run against fakes of
// the window, the tab browser, the mux and the text input processor.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { TASK_HELPER } from './_task.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = file => fs.readFileSync(path.join(JUGGLER, file), 'utf8');
const registry = read('TargetRegistry.js');
const handler = read('protocol/PageHandler.js');
const agent = read('content/PageAgent.js');

// The text of a method from its name (with the words before it) to the brace that closes it.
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

// Pages of one client, each in a tab of a window: the variables of TargetRegistry's module (the chain of the
// activations, the page the client activated last) are shared by all of them. `world.front` is what a person has in
// front: a window of the client, or the popup.
function client() {
  const world = {sent: [], mouse: [], focusCalls: 0};
  const Services = {focus: {get activeWindow() { return world.front; }}};
  const helper = {awaitEvent: async () => {}, awaitFirst: async () => true};
  const activation = ['isInFront()', 'pageInFront()', 'async activateAndRun(']
      .filter(head => registry.includes('\n  ' + head)).map(head => methodText(registry, head)).join(',\n');
  // The bound of the wait for "activate" is a constant of the module: taken from it, never restated here.
  const activationWait = registry.match(/^const ACTIVATION_WAIT_MS = [^;\n]+;/m)?.[0] ?? '';
  const newTarget = new Function('Services', 'helper',
      'let lastPageActivatedByClient = null;\nlet globalTabAndWindowActivationChain = Promise.resolve();\n' +
      'const windowsThatSayNoActivation = new WeakSet();\n' +
      activationWait + '\n' +
      'return () => ({\n' + activation + '\n});')(Services, helper);
  const methods = ["async ['Page.dispatchKeyEvent'](", '_keyBirth(', 'async _releaseBehind(', '_heldKey(', 'async _dispatchMouseEvent(']
      .filter(head => handler.includes('\n  ' + head)).map(head => methodText(handler, head)).join(',\n');
  const newHandler = new Function('_stealthfoxHumanize', 'EventWatcher', 'tracePageHandler',
      'return () => ({\n' + methods + '\n});')({enabled: () => false}, class {}, () => {});

  world.popup = {};
  const registryOfPages = {_browserToTarget: new Map()};
  world.window = () => {
    const window = {focus: () => { world.focusCalls++; world.front = window; }};
    window.gBrowser = {selectedTab: null};
    window.windowUtils = {DEFAULT_MOUSE_POINTER_ID: 0, jugglerKeyBirth: at => at};
    return window;
  };
  world.page = (name, window = world.window()) => {
    const tab = {linkedBrowser: {documentGlobal: window}};
    window.gBrowser.selectedTab = tab;
    world.front = window;
    const target = newTarget();
    target._tab = tab;
    target._window = window;
    target._registry = registryOfPages;
    registryOfPages._browserToTarget.set(tab.linkedBrowser, target);
    const object = newHandler();
    object._isDragging = false;
    object._keyRoots = new Map();
    object._pageTarget = target;
    object._passInputGate = async () => ({born: () => null, birthToDeclare: () => 0});
    // What has the focus once a page is brought forward is another test's.
    object._rootForInput = async () => object._focusedRootId();
    object._focusedRootId = (page, channel = object._contentChannel) => { channel.mainRootId(); return world.focusedRoot ?? name; };
    object._contentChannel = {mainRootId: () => name, sendTo: async (root, namespace, method, event) => { world.sent.push({page: name, root, event}); }};
    target.channel = () => object._contentChannel;
    object._holdReleaseForItsPress = async () => {};
    object._awaitFirstPaint = async () => {};
    object._pagePixels = async () => ({browser: name, contains: () => true, inBrowser: (x, y) => ({x, y})});
    object._watchRollupOfPress = () => {};
    object._watchPopupOpenedByPress = () => {};
    object._disposeDragGestureWatcher = () => {};
    object._pageEventSink = object._pendingEventWatchers = null;
    object._adoptDragSessionIfStarted = async () => {};
    object._endGesture = () => {};
    object._endPress = () => {};
    object._pressAckOf = () => null;
    object._awaitInputHandled = async () => null;
    object._sendMouseEvent = (win, type) => {
      world.mouse.push({page: name, type, inFront: world.front === window && window.gBrowser.selectedTab === tab});
      return 1;
    };
    return {
      window, target,
      key: (type, key = 'Enter', code = key) => object['Page.dispatchKeyEvent']({type, key, code}),
      mouse: (type, buttons = type === 'mouseup' ? 0 : 1) => object._dispatchMouseEvent(
          {type, x: 1, y: 1, button: 0, clickCount: 1, modifiers: 0, buttons, latency: 0},
          null, {mustWait: () => false, release: () => {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0}, {settle: () => {}}),
    };
  };
  return world;
}

test('the release of the key that opened a popup does not bring the opener back to the front', async () => {
  const w = client();
  const a = w.page('a');
  w.focusedRoot = 10;
  await a.key('keydown');
  const popup = w.page('popup');   // the keydown clicked a button: a popup is in front
  w.focusedRoot = 99;
  await a.key('keyup');
  assert.equal(w.front, popup.window, 'the opener came back in front of its popup');
  assert.equal(w.focusCalls, 1, 'only the keydown focused the window');
  assert.equal(w.sent[1].event.behind, true, 'the page is told the key is let go behind');
  assert.equal(w.sent[1].root, 10, 'the release goes to the process that took the keydown');
});

test('the release of the button that opened a popup leaves the popup in front, a move with it held too', async () => {
  const w = client();
  const a = w.page('a');
  await a.mouse('mousedown');
  w.front = w.popup;
  await a.mouse('mousemove', 1);
  await a.mouse('mouseup');
  assert.equal(w.front, w.popup);
  assert.equal(w.focusCalls, 1);
  assert.deepEqual(w.mouse.map(m => m.type), ['mousedown', 'mousemove', 'mouseup']);
});

test('a keydown brings the page to the front, and its release in front is delivered as ever', async () => {
  const w = client();
  const a = w.page('a');
  w.front = w.popup;
  await a.key('keydown');
  assert.equal(w.front, a.window, 'the keydown did not bring the page to the front');
  await a.key('keyup');
  assert.ok(!w.sent[1].event.behind);
});

for (const popup of ['a popup in a tab', 'a popup window']) {
  test(`the release behind ${popup} is delivered to it, with no keydown before it`, async () => {
    const w = client();
    const a = w.page('a');
    w.focusedRoot = 10;
    await a.key('keydown', 'Shift');
    w.page('popup', popup === 'a popup in a tab' ? a.window : undefined);   // the page opened it: not the client
    w.focusedRoot = 99;
    await a.key('keyup', 'Shift');
    assert.deepEqual(w.sent.map(s => [s.page, s.root, s.event.type, !!s.event.behind]), [
      ['a', 10, 'keydown', false],
      ['a', 10, 'keyup', true],
      ['popup', 99, 'keyup', false],
    ]);
  });
}

test('with no page of the client in front the release reaches its page as ever', async () => {
  const w = client();
  const a = w.page('a');
  await a.key('keydown');
  for (const nothing of [w.popup, null]) {
    w.front = nothing;   // a window with no page yet, or no active window for a moment
    w.sent.length = 0;
    await a.key('keyup');
    assert.deepEqual(w.sent.map(s => [s.page, s.event.type, !!s.event.behind]), [['a', 'keyup', false]]);
  }
  assert.equal(w.focusCalls, 1, 'the release raised nothing');
});

test('a page in front with no root yet does not fail the release of the client', async () => {
  const w = client();
  const a = w.page('a');
  await a.key('keydown');
  const popup = w.page('popup');
  popup.target.channel = () => ({mainRootId: () => { throw new TypeError('linkedBrowser() is null'); }, sendTo: async () => {}});
  await a.key('keyup');
  assert.deepEqual(w.sent.map(s => [s.page, s.event.type, !!s.event.behind]), [['a', 'keydown', false], ['a', 'keyup', true]]);
});

for (const place of ['two windows', 'two tabs of one window']) {
  const two = () => {
    const w = client();
    const a = w.page('a');
    const b = w.page('b', place === 'two windows' ? w.window() : a.window);
    return {w, a, b};
  };

  test(`two pages driven together, ${place}: each gets the release of its key`, async () => {
    for (const together of [false, true]) {
      const {w, a, b} = two();
      const calls = [() => a.key('keydown'), () => b.key('keydown'), () => a.key('keyup'), () => b.key('keyup')];
      if (together)
        await Promise.all(calls.map(call => call()));
      else
        for (const call of calls)
          await call();
      assert.deepEqual(w.sent.map(s => [s.page, s.event.type, !!s.event.behind]),
          [['a', 'keydown', false], ['b', 'keydown', false], ['a', 'keyup', false], ['b', 'keyup', false]]);
    }
  });

  test(`two pages driven together, ${place}: each gets its move and its release of the button in front`, async () => {
    const {w, a, b} = two();
    await a.mouse('mousedown');
    await b.mouse('mousedown');
    await a.mouse('mousemove', 1);
    await b.mouse('mousemove', 1);
    await a.mouse('mouseup');
    await b.mouse('mouseup');
    assert.deepEqual(w.mouse.map(m => [m.page, m.type, m.inFront]), [['a', 'mousedown', true], ['b', 'mousedown', true],
      ['a', 'mousemove', true], ['b', 'mousemove', true], ['a', 'mouseup', true], ['b', 'mouseup', true]]);
  });
}

test('a page the client opens after the gesture began is one it brought to the front', () => {
  assert.match(methodText(registry, 'async _newPageInternal('), /lastPageActivatedByClient = null;\s*\n\s*didCreateFirstPage/);
});

test('behind, the text input processor lets a modifier go with no event, and nothing is done for another key', async () => {
  const names = /const MODIFIER_KEYS = new Set\((\[[\s\S]*?\])\);/.exec(agent);
  const calls = [];
  const tip = {KEY_DONT_DISPATCH_MODIFIER_KEY_EVENT: 16, setNextKeyBirth: () => {},
    keyup: (event, flags) => calls.push(['keyup', event.key, flags])};
  const object = new Function('MODIFIER_KEYS', 'Services',
      'return {\n' + TASK_HELPER + ',\n' + methodText(agent, 'async _dispatchKeyEvent(') + '\n};')(
      new Set(names ? new Function('return ' + names[1])() : []), {tm: {dispatchToMainThread: task => setImmediate(task)}});
  class KeyboardEvent { constructor(type, init) { this.key = init.key; } }
  const context = {textInputProcessor: () => tip, domWindow: () => ({KeyboardEvent, browsingContext: {top: {id: 7}}})};
  object._frameTree = {mainFrame: () => context};
  const release = key => object._dispatchKeyEvent({type: 'keyup', key, code: key, keyCode: 16, location: 0,
    born: 0, behind: true});
  await release('Shift');
  await release('Enter');
  assert.deepEqual(calls, [['keyup', 'Shift', 16]]);
});
