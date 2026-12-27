// RULE: the first gesture (mouse, wheel; drag is made of mouse events) on a frameLoader waits until the browser window has
// been composited without the previous document, and a key never waits. The previous document, kept in the back/forward
// cache, stays painted until the new one's paint reaches the parent, so a point of the screen goes to the process of the
// OLD page and the input is lost.
//
// Two waits, on events, never a time. In the content: until it is no longer painting-suppressed (its answer follows
// DidUnsuppressPainting on the same channel, so the parent has released the old paint when it arrives). Then in the
// parent: ONE MozAfterPaint of the window, for the paint pending at that moment. Neither ends with no paint: a document
// that goes away, a tab that crashed or a main root that left, a channel rejected, a window that does not paint (hidden,
// minimized). A document still loading, or hidden, does not wait. The bound and the dialog of every input wait hold, and the
// bound is no error here: the gesture goes, and the frameLoader is asked again.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8');
const handler = read('protocol/PageHandler.js');
const agent = read('content/PageAgent.js');

// The text of the method `name` of the class, by matching its braces.
function methodText(code, name) {
  const at = code.search(new RegExp('^  (?:async )?' + name + '[(]', 'm'));
  assert.ok(at >= 0, name + ' is a method');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + name);
}

const build = (code, names, globals) => new Function(...Object.keys(globals),
    'return {\n' + names.map(name => methodText(code, name)).join(',\n') + '\n};')(...Object.values(globals));

const tick = () => new Promise(resolve => setImmediate(resolve));

// The browser window: `pending` is isMozAfterPaintPending, `paint(id)` dispatches the MozAfterPaint of transaction `id`.
function browserWindow({pending = false, hidden = false, state = 3, last = 10} = {}) {
  const utils = {isMozAfterPaintPending: pending, lastTransactionId: last};
  return {windowUtils: utils, document: {hidden}, windowState: state, STATE_MINIMIZED: 2, onPaint: null,
    paint(transactionId) { this.onPaint?.({transactionId}); }};
}

function parent(answers, win = browserWindow()) {
  const listeners = new Map();
  const helper = {
    addEventListener: (target, type, fn) => { target.onPaint = fn; listeners.set(type, fn); return type; },
    on: (target, event, fn) => { listeners.set(event, fn); return event; },
    removeListeners: offs => offs.splice(0).forEach(event => listeners.delete(event)),
  };
  const PageTarget = {Events: {DialogOpened: 'dialog', Crashed: 'crashed', ContentDetached: 'detached'}};
  const timers = [];
  const object = build(handler, ['_awaitBounded', '_awaitFirstPaint', '_awaitWindowComposited'],
      {helper, PageTarget, setTimeout: fn => timers.push(fn), clearTimeout: () => {}, ChromeUtils: {now: () => 0}});
  const asked = [];
  Object.assign(object, {
    _paintedFrameLoaders: new WeakSet(),
    _pageTarget: {dialogs: () => [], _linkedBrowser: {frameLoader: {}}, _window: win},
    _contentPage: {send: name => { asked.push(name); return answers.shift()(); }},
  });
  const emit = (event, value) => listeners.get(event)?.(value);
  // the bound of 5 s is five turns of 1 s
  const expire = () => { for (let turn = 0; turn < 5; turn++) timers.splice(0).forEach(fn => fn()); };
  return {object, asked, emit, listeners, expire};
}

test('a frameLoader seen painted is asked once, another one again', async () => {
  const painted = () => Promise.resolve('painted');
  const {object, asked} = parent([painted, painted]);
  await object._awaitFirstPaint();
  await object._awaitFirstPaint();
  assert.deepEqual(asked, ['firstPaint']);
  object._pageTarget._linkedBrowser.frameLoader = {};
  await object._awaitFirstPaint();
  assert.equal(asked.length, 2);
});

test('a new document of the top asks again, even on the same frameLoader (restored from the cache)', async () => {
  const painted = () => Promise.resolve('painted');
  const {object, asked} = parent([painted, painted]);
  const commit = build(handler, ['_commitNow'], {})._commitNow;
  Object.assign(object, {_endWorkersBelow: () => {}, _emitFrameKeyed: () => {}, _payReady: () => {},
    _forgetFramesBelow: () => {}, _reannounceAfterRestore: () => {}, _announceHeldBackFramesBelow: () => {}});
  await object._awaitFirstPaint();
  // A subframe's commit, and a commit of the document the top has already, forget nothing.
  commit.call(object, {frameId: 'subframe-2', navigationId: 'nav-1'});
  commit.call(object, {frameId: 'mainframe-1', navigationId: 'nav-2', newDocument: false});
  await object._awaitFirstPaint();
  assert.equal(asked.length, 1);
  commit.call(object, {frameId: 'mainframe-1', navigationId: 'nav-bfcache-3'});
  await object._awaitFirstPaint();
  assert.equal(asked.length, 2);
});

test('a document that did not paint, or a channel that went away, lets the gesture go and is asked again', async () => {
  const {object, asked} = parent([
    () => Promise.resolve('unpainted'),
    () => Promise.reject(new Error('went away')),
    () => Promise.resolve('painted'),
  ]);
  await object._awaitFirstPaint();
  await object._awaitFirstPaint();
  await object._awaitFirstPaint();
  assert.equal(asked.length, 3);
});

for (const [what, event, value] of [['a crash', 'crashed', undefined], ['a main root that left', 'detached', {isMain: true}]]) {
  test(what + ' ends the wait of an answer that never comes, and the listeners are removed', async () => {
    const {object, emit, listeners} = parent([() => new Promise(() => {})]);
    let done = false;
    const wait = object._awaitFirstPaint().then(() => { done = true; });
    await tick();
    assert.equal(done, false);
    emit(event, value);
    await wait;
    assert.equal(listeners.size, 0);
  });
}

test('the root of an iframe that left does not end the wait', async () => {
  let answer;
  const {object, emit} = parent([() => new Promise(resolve => { answer = resolve; })]);
  let done = false;
  const wait = object._awaitFirstPaint().then(() => { done = true; });
  await tick();
  emit('detached', {isMain: false});
  await tick();
  assert.equal(done, false);
  answer('painted');
  await wait;
});

const painted = () => Promise.resolve('painted');

async function started(object) {
  const state = {done: false};
  state.wait = object._awaitFirstPaint().then(() => { state.done = true; });
  await tick();
  await tick();
  return state;
}

test('a window with a paint pending holds the gesture until the paint after the one it had', async () => {
  const win = browserWindow({pending: true});
  const {object, listeners} = parent([painted], win);
  const state = await started(object);
  assert.equal(state.done, false);
  win.paint(10);
  await tick();
  assert.equal(state.done, false, 'the transaction already seen is not the one');
  win.paint(11);
  await state.wait;
  assert.equal(listeners.size, 0);
});

test('a paint that leaves nothing pending ends the wait, whatever its transaction', async () => {
  const win = browserWindow({pending: true});
  const {object} = parent([painted], win);
  const state = await started(object);
  win.windowUtils.isMozAfterPaintPending = false;
  win.paint(10);
  await state.wait;
});

for (const [what, options] of [['with nothing to paint', {pending: false}], ['hidden', {pending: true, hidden: true}],
  ['minimized', {pending: true, state: 2}]]) {
  test('a window ' + what + ' holds nothing', async () => {
    const {object, listeners} = parent([painted], browserWindow(options));
    await object._awaitFirstPaint();
    assert.equal(listeners.size, 0);
  });
}

for (const [what, options] of [['hidden', {pending: true, hidden: true}], ['minimized', {pending: true, state: 2}]]) {
  test('a window ' + what + ' is not seen painted: the next gesture asks again', async () => {
    const {object, asked} = parent([painted, painted], browserWindow(options));
    await object._awaitFirstPaint();
    await object._awaitFirstPaint();
    assert.equal(asked.length, 2);
  });
}

for (const [what, answer, options] of [['a window that never paints', painted, {pending: true}],
  ['a document that never answers', () => new Promise(() => {}), {}]]) {
  test(what + ': at the bound the gesture goes, with no error, and the next one asks again', async () => {
    const {object, asked, listeners, expire} = parent([answer, painted], browserWindow(options));
    const state = await started(object);
    assert.equal(state.done, false);
    expire();
    await state.wait;
    assert.equal(listeners.size, 0);
    const again = await started(object);
    expire();
    await again.wait;
    assert.equal(asked.length, 2);
  });
}

for (const [what, event, value] of [['a crash', 'crashed', undefined], ['a main root that left', 'detached', {isMain: true}]]) {
  test(what + ' ends the wait of a window that does not paint', async () => {
    const {object, emit, listeners} = parent([painted], browserWindow({pending: true}));
    const state = await started(object);
    assert.equal(state.done, false);
    emit(event, value);
    await state.wait;
    assert.equal(listeners.size, 0);
  });
}

function content({suppressed = true, readyState = 'complete', hidden = false} = {}) {
  const added = new Map();
  const target = name => ({
    addEventListener: (type, fn) => added.set(name + ':' + type, fn),
    removeEventListener: type => added.delete(name + ':' + type),
  });
  const utils = {paintingSuppressed: suppressed};
  const win = {...target('window'), windowUtils: utils, document: {readyState, hidden},
    docShell: {chromeEventHandler: target('handler')}};
  const object = build(agent, ['_firstPaint'], {});
  object._frameTree = {mainFrame: () => ({domWindow: () => win})};
  return {object, utils, added};
}

test('the content answers at once for a painted, a loading or a hidden document', async () => {
  assert.equal(await content({suppressed: false}).object._firstPaint(), 'painted');
  assert.equal(await content({readyState: 'interactive'}).object._firstPaint(), 'unpainted');
  assert.equal(await content({hidden: true}).object._firstPaint(), 'unpainted');
});

test('a suppressed document answers at the paint that finds it unsuppressed', async () => {
  const {object, utils, added} = content();
  let answer;
  const wait = object._firstPaint().then(value => { answer = value; });
  await tick();
  added.get('handler:MozAfterPaint')();
  await tick();
  assert.equal(answer, undefined, 'a paint while suppressed is not the one');
  utils.paintingSuppressed = false;
  added.get('handler:MozAfterPaint')();
  await wait;
  assert.equal(answer, 'painted');
  assert.equal(added.size, 0);
});

test('a document that goes away answers that it did not paint', async () => {
  const {object, added} = content();
  const wait = object._firstPaint();
  await tick();
  added.get('window:pagehide')();
  assert.equal(await wait, 'unpainted');
  assert.equal(added.size, 0);
});

test('the mouse and the wheel wait for it before anything in their activation, a key does not', () => {
  for (const name of ['_dispatchMouseEvent', '_dispatchWheelEvent']) {
    assert.match(methodText(handler, name), /activateAndRun\(async \(\) => \{\s*await this\._awaitFirstPaint\(\);/, name);
  }
  assert.equal(handler.match(/await this\._awaitFirstPaint\(\);/g).length, 2);
  assert.match(agent, /firstPaint: this\._firstPaint\.bind\(this\),/);
});

// The channel goes through the mux, which refuses a method it has no route for: the rejection reads like a channel
// that went away, and the gate would let every gesture go without ever waiting.
test('the mux has a route for it, to the main root', () => {
  const mux = read('ContentMux.js');
  assert.match(mux, /^  firstPaint: toMain,$/m);
});
