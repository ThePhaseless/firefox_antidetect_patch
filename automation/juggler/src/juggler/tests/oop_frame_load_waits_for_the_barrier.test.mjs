// The `load` of a frame waits for a barrier sent to the processes below it, and for nothing else (firefox-70).
//
// A document's `load` does not fire while an iframe of another process is in its initial load (dom/ipc/BrowserBridgeChild.cpp
// FinishInit -> Document::OOPChildLoadStarted blocks the embedder's onload until the iframe's own `load` has run and told it).
// And the process of the iframe says the first document of the iframe (`frameDocumentInserted`) before its `load`, on the same
// channel as everything it says. So when the top's `load` reaches the parent, what each process below it said before is on the
// wire of that process: a barrier sent to it, and answered, comes after it. The `load` is told when every process below has
// answered or cannot (its root went, the frame went, the actor was destroyed). No timer decides, and no state of a frame below
// does: the old wait for "the first document of a frame the registry sees loading" never ended for a relay the registry dropped
// (FrameNavigations drops one it does not know) or for a frame the lifecycle dropped before the client heard of it.
//
// The mechanism is PageHandler._emitFrameKeyed / _framesToAskBelow / _holdLoadBehindBarrier. Tests here:
//   1  a relay the registry dropped does not hold the load       2  a held-back frame that is dropped does not hold it
//   3  a name that is refused: the commit goes out with name '' and the load behind it
//   4  one barrier per process; none when every frame below is in the top's process
//   5  a refused barrier releases the load before what followed it
//   6  a frame added after the load does not hold it             7  (a_detached_frame_says_the_network_ends_held_behind_its_load)
//   8  the name gate, then the barrier gate, in either order     9  every order of the events ends every hold (no timers)
//   +  a dialog open in the process below pauses its channel: the barrier waits for it, then the load is told once
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { until, settle } from './_turns.mjs';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}
const plain = x => JSON.parse(JSON.stringify(x));

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } }, Ci: {}, ChromeUtils: { importESModule: () => ({}) },
}, ['Helper']);
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);
const { SimpleChannel } = load('SimpleChannel.js', {
  dump: () => {}, ChromeUtils: { importESModule: () => ({ setTimeout }) },
}, ['SimpleChannel']);
const { ContentMux } = load('ContentMux.js', {}, ['ContentMux']);
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: {}, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations } : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1', F2 = 'subframe-2', F3 = 'subframe-3', F4 = 'subframe-4';

// The page: a top, an iframe F2 below it, F3 below F2, F4 below the top. `rootOf` says the process (root) of each frame,
// by its number; the default is a process of its own for each, as with sites isolated. Every call to a process is
// recorded in `calls` ({method, params, resolve, reject}) and waits for the test to answer it.
function pageHandler({ rootOf = n => n } = {}) {
  const events = [];
  const h = Object.create(PageHandler.prototype);
  h._workersNotToldYet = new Map();
  h._workers = new Map();
  h._droppedFrameIds = new Set();
  h._restoreBeingSaid = false;
  h._session = { emitEvent: (name, payload) => events.push([name, plain(payload)]) };
  h._reportedFrameIds = new Set([TOP, F2, F3, F4]);
  h._liveFrameIds = new Set([TOP, F2, F3, F4]);
  h._parentOfFrame = new Map([[F2, TOP], [F3, F2], [F4, TOP]]);
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map();
  h._eventsAfterName = new Map(); h._heldBackFrames = new Map();
  h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  h._pageTarget = { frameIdToBrowsingContext: id => ({ id: Number(id.split('-')[1]) }) };
  h._contentChannel = { frameRootOf: browsingContext => rootOf(browsingContext.id) };
  const calls = [];
  h._contentPage = { send: (method, params) => new Promise((resolve, reject) => calls.push({ method, params, resolve, reject })) };
  const ofMethod = method => calls.filter(call => call.method === method);
  return { h, events, calls, barriers: () => ofMethod('barrier'), names: () => ofMethod('frameName') };
}

const told = events => events.map(([name, p]) =>
  name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : name === 'Page.eventFired' ? p.name + ' ' + p.frameId : name);
const flush = async () => { for (let i = 0; i < 10; i++) await Promise.resolve(); };
const topLoad = h => h._emitFrameKeyed('Page.eventFired', { frameId: TOP, name: 'load' }, TOP);
const answerAll = list => { for (const call of list) call.resolve(call.method === 'frameName' ? { name: 'n' } : undefined); };

test('1 a relay the registry dropped does not hold the load: one barrier, answered, the load is told once', async () => {
  const { h, events, barriers } = pageHandler({ rootOf: n => (n === 3 ? 2 : n) });
  // the parent saw the request of F2's document; the relay of F2's process carries another navigation id: the registry drops
  // it (FrameNavigations.onDocumentInserted, "its navigation is not pending, replaced or returned"), and F2 stays "loading"
  h._frameNavigations.onDocumentRequest(F2, 'nav-2', 'http://b.test/mid');
  h._frameNavigations.onDocumentInserted(F2, 'http://b.test/mid', '', 'nav-unknown');
  events.length = 0;
  topLoad(h);
  assert.deepEqual(told(events), [], 'the load waits for the barrier');
  assert.deepEqual(barriers().map(b => b.params.frameId), [F2, F4], 'one barrier to each process below: F2 (with F3), F4');
  answerAll(barriers());
  await flush();
  assert.deepEqual(told(events), ['load ' + TOP], 'told once, though F2 never got its first document');
});

test('2 a frame held back that the lifecycle drops does not hold the load', async () => {
  const { h, events, barriers } = pageHandler();
  h._liveFrameIds = new Set([TOP]); h._parentOfFrame = new Map(); h._reportedFrameIds = new Set([TOP]);
  h._heldBackFrames.set(F2, { frameId: F2, parentFrameId: TOP });
  topLoad(h);
  assert.equal(barriers().length, 1, 'a frame held back is below the top: it is asked');
  h._dropBufferedFrameEvents(F2);        // the browsing context went before the client heard of it
  assert.deepEqual(told(events), []);
  barriers()[0].reject(new Error('Failed to find frame with id = ' + F2));     // the mux: the frame is gone
  await flush();
  assert.deepEqual(told(events), ['load ' + TOP]);
  assert.equal(h._barrierQueues().size, 0);
});

test('3 a name that is refused: the commit goes out with name "" and the load behind it, once', async () => {
  const { h, events, names, barriers } = pageHandler();
  h._onNavigationCommitted({ frameId: F2, navigationId: 'nav-2', url: 'http://b.test/mid', name: '' });
  topLoad(h);
  assert.equal(names().length, 1);
  assert.deepEqual(told(events), []);
  names()[0].reject(new Error('Failed to find frame with id = ' + F2));     // the actor of the embedder was destroyed (ContentMux.unbindRoot)
  await flush();
  assert.deepEqual(told(events), ['commit ' + F2], 'the commit has gone, the load asks its barrier now');
  assert.equal(events[0][1].name, '');
  answerAll(barriers());
  await flush();
  assert.deepEqual(told(events), ['commit ' + F2, 'load ' + TOP]);
});

test('4 one barrier per process below, and none when every frame below is in the process of the frame', async () => {
  // F2 and F3 in one process, F4 in another: two barriers
  let world = pageHandler({ rootOf: n => (n === 3 ? 2 : n) });
  topLoad(world.h);
  assert.deepEqual(world.barriers().map(b => b.params.frameId), [F2, F4]);
  // the middle frame's own load asks only the process below it
  world = pageHandler({ rootOf: n => (n === 3 ? 2 : n) });
  world.h._emitFrameKeyed('Page.eventFired', { frameId: F2, name: 'load' }, F2);
  assert.deepEqual(world.barriers().map(b => b.params.frameId), [], 'F3 is in the process of F2: the channel orders it');
  // every frame in the top's process: no barrier, and the load goes at once
  world = pageHandler({ rootOf: () => 1 });
  topLoad(world.h);
  assert.equal(world.calls.length, 0);
  assert.deepEqual(told(world.events), ['load ' + TOP], 'told in the same task');
  // a frame whose browsing context is gone is not asked
  world = pageHandler();
  world.h._pageTarget = { frameIdToBrowsingContext: id => (id === F2 ? undefined : { id: Number(id.split('-')[1]) }) };
  topLoad(world.h);
  assert.deepEqual(world.barriers().map(b => b.params.frameId), [F3, F4]);
  // a process that is not known yet keeps every one of its frames
  world = pageHandler({ rootOf: n => (n === 1 ? 1 : null) });
  topLoad(world.h);
  assert.deepEqual(world.barriers().map(b => b.params.frameId), [F2, F3, F4]);
});

test('5 a refused barrier releases the load before what the frame said after it', async () => {
  const { h, events, barriers } = pageHandler();
  topLoad(h);
  h._emitFrameKeyed('Runtime.console', { type: 'log' }, TOP);
  h._emitFrameKeyed('Page.eventFired', { frameId: TOP, name: 'pageshow' }, TOP);
  assert.deepEqual(told(events), []);
  for (const barrier of barriers())
    barrier.reject(new Error('Failed "barrier": root is disposed.'));
  await flush();
  assert.deepEqual(told(events), ['load ' + TOP, 'Runtime.console', 'pageshow ' + TOP]);
});

test('6 a frame added after the load does not hold it', async () => {
  const { h, events, barriers } = pageHandler();
  h._liveFrameIds.delete(F4); h._parentOfFrame.delete(F4);
  topLoad(h);
  assert.deepEqual(barriers().map(b => b.params.frameId), [F2, F3]);
  h._onFrameAttached({ frameId: F4, parentFrameId: TOP });
  h._onFrameSeenByTheParent({ frameId: 'subframe-5', parentFrameId: F2 });
  assert.equal(barriers().length, 2, 'no barrier for what came after the load');
  answerAll(barriers());
  await flush();
  assert.deepEqual(told(events).filter(name => name.startsWith('load')), ['load ' + TOP]);
});

test('8 the name gate, then the barrier gate: the commit, then the load, once, whichever answers first', async () => {
  for (const first of ['the name', 'the barrier']) {
    const { h, events, names, barriers } = pageHandler();
    if (first === 'the barrier') {
      // the load went first: its barrier is asked; then F2's commit arrives and waits for its name
      topLoad(h);
      h._onNavigationCommitted({ frameId: F2, navigationId: 'nav-2', url: 'http://b.test/mid', name: '' });
      assert.equal(barriers().length, 3);
      answerAll(barriers());
      await flush();
      assert.deepEqual(told(events), [], 'the load waits behind the commit that waits for its name');
      answerAll(names());
    } else {
      h._onNavigationCommitted({ frameId: F2, navigationId: 'nav-2', url: 'http://b.test/mid', name: '' });
      topLoad(h);
      answerAll(names());
      await flush();
      assert.deepEqual(told(events), ['commit ' + F2], 'the name gate is first: the barrier is asked after the commit');
      answerAll(barriers());
    }
    await flush();
    assert.deepEqual(told(events), ['commit ' + F2, 'load ' + TOP], 'after ' + first);
    assert.equal(h._barrierQueues().size + h._eventsAfterName.size, 0);
  }
});

// ---- 9 every hold ends ----------------------------------------------------------------------

const OPS = ['relay F2', 'top load', 'detach F2', 'drop F2', 'answer names', 'answer barriers', 'relay F3'];

function permutations(items) {
  if (items.length <= 1)
    return [items];
  const out = [];
  items.forEach((item, i) => {
    for (const rest of permutations([...items.slice(0, i), ...items.slice(i + 1)]))
      out.push([item, ...rest]);
  });
  return out;
}

function run(order) {
  const world = pageHandler();
  const { h, calls } = world;
  h._frameNavigations.onDocumentRequest(F2, 'nav-2', 'http://b.test/mid');
  h._frameNavigations.onDocumentRequest(F3, 'nav-3', 'http://c.test/leaf');
  const done = new Set();
  const steps = {
    'relay F2': () => h._frameNavigations.onDocumentInserted(F2, 'http://b.test/mid', '', 'nav-2'),
    'top load': () => { topLoad(h); h._emitFrameKeyed('Runtime.console', { type: 'after the load' }, TOP); },
    'detach F2': () => h._onFrameDetached(F2),
    'drop F2': () => h._dropBufferedFrameEvents(F2),
    'answer names': () => answerAll(calls.filter(c => c.method === 'frameName' && !done.has(c)).map(c => { done.add(c); return c; })),
    'answer barriers': () => answerAll(calls.filter(c => c.method === 'barrier' && !done.has(c)).map(c => { done.add(c); return c; })),
    'relay F3': () => h._frameNavigations.onDocumentInserted(F3, 'http://c.test/leaf', '', 'nav-3'),
  };
  return { world, steps, done };
}

test('9 every hold ends: all the orders of relay, load, detach, drop, answers (no timers)', async () => {
  const orders = permutations(OPS);
  assert.equal(orders.length, 5040);
  for (const order of orders) {
    const { world, steps, done } = run(order);
    const { h, events, calls } = world;
    for (const op of order) {
      steps[op]();
      await Promise.resolve();       // one turn of the microtasks between two events, as the channels give
    }
    // the end of the world: every call that is still pending is rejected, until nothing is
    await flush();
    for (let round = 0; round < 10; round++) {
      const pending = calls.filter(call => !done.has(call));
      if (!pending.length)
        break;
      for (const call of pending) {
        done.add(call);
        call.reject(new Error('Failed to find frame with id = ' + (call.params.frameId ?? call.params.childFrameId)));
      }
      await flush();
    }
    await flush();
    const label = order.join(' > ');
    const toldNames = told(events);
    const loads = toldNames.filter(name => name === 'load ' + TOP);
    assert.equal(loads.length, order.includes('top load') ? 1 : 0, 'the load is told once iff it was said: ' + label + ' -> ' + toldNames.join(', '));
    assert.equal(h._barrierQueues().size, 0, 'no load is held behind a barrier: ' + label);
    assert.equal(h._eventsAfterName.size, 0, 'no event is held behind a name: ' + label);
    if (loads.length)
      assert.ok(toldNames.indexOf('load ' + TOP) < toldNames.indexOf('Runtime.console'), 'what the frame said after its load stays behind it: ' + label);
    assert.equal(toldNames.filter(name => name === 'Runtime.console').length, order.includes('top load') ? 1 : 0, label);
  }
});

// ---- a dialog in the process below ----------------------------------------------------------

// The content process of one root, as content_mux_roots_end.test.mjs has it: a SimpleChannel whose `barrier` answers nothing.
function startContent(label) {
  const channel = new SimpleChannel('content-' + label, 'process-x');
  const content = { label, channel, calls: [] };
  const handler = { barrier: () => { content.calls.push('barrier'); return undefined; } };
  channel.register('page', handler);
  const actor = {
    browsingContext: null, actorName: 'JugglerFrame', receiveMessage() {},
    sendAsyncMessage(name, obj) { queueMicrotask(() => channel._onMessage(structuredClone(obj))); },
  };
  channel.setTransport({ sendMessage: obj => actor.receiveMessage({ data: structuredClone(obj) }), dispose() {} });
  content.actor = actor;
  return content;
}

test('+ a dialog open in the process below pauses its channel: the barrier waits for it, and the load is told once after it', async () => {
  const bcTop = { id: 1, parent: null, currentWindowGlobal: { isProcessRoot: true } };
  const bcF2 = { id: 2, parent: bcTop, currentWindowGlobal: { isProcessRoot: true } };
  const bcs = new Map([[TOP, bcTop], [F2, bcF2]]);
  const pageTarget = { linkedBrowser: () => ({ browsingContext: { id: 1 } }), frameIdToBrowsingContext: id => bcs.get(id) };
  const mux = new ContentMux({ pageTarget, name: 'page', uid: 'parent', createChannel: (name, uid) => new SimpleChannel(name, uid) });
  const below = startContent('f2');
  mux.bindRoot(2, below.actor, { isMain: false });
  const { h, events } = pageHandler();
  h._liveFrameIds = new Set([TOP, F2]); h._parentOfFrame = new Map([[F2, TOP]]); h._reportedFrameIds = new Set([TOP, F2]);
  h._pageTarget = pageTarget; h._contentChannel = mux; h._contentPage = mux.connect('page');
  await settle();

  below.channel.pause();                        // DOMWillOpenModalDialog in the process of F2 (JugglerFrameChild.handleEvent)
  topLoad(h);
  await settle();
  assert.deepEqual(below.calls, [], 'the barrier is kept by the paused channel');
  assert.deepEqual(told(events), [], 'the load waits for the dialog');
  below.channel.resumeSoon();                   // DOMModalDialogClosed: the client dismissed the dialog (Page.dialogOpened told it)
  await until('the barrier is answered', () => below.calls.length === 1 && told(events).length === 1);
  await settle();
  assert.deepEqual(below.calls, ['barrier']);
  assert.deepEqual(told(events), ['load ' + TOP], 'told once, after the dismissal');
});
