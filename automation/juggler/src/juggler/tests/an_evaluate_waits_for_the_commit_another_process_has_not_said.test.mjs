// The answer of a script waits for the commit a process below has not said yet, and for nothing else.
//
// The process of a frame says the commit of its document; the process of the embedder answers the script. Nothing orders
// the two channels, so a script that saw the `load` of an iframe could be answered before the client was told of the
// document: `frame.name` and `frame.url` read empty right after it. The parent has the window global of the document
// before the `load` reaches the embedder, so it knows which frame has a document that was not said, and asks a barrier
// of that process only.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } }, Ci: {}, ChromeUtils: { importESModule: () => ({}) },
}, ['Helper']);
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: {}, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations } : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1', F2 = 'subframe-2';
const flush = async () => { for (let i = 0; i < 20; i++) await Promise.resolve(); };

// A top with one iframe in a process of its own. `document` is the window global the parent has for the iframe.
function pageHandler({ rootOf = n => n } = {}) {
  const log = [];
  const h = Object.create(PageHandler.prototype);
  h._workersNotToldYet = new Map(); h._workers = new Map(); h._droppedFrameIds = new Set();
  h._session = { emitEvent: (name, payload) => log.push(name + ' ' + (payload.frameId || '')) };
  h._reportedFrameIds = new Set([TOP, F2]); h._liveFrameIds = new Set([TOP, F2]); h._parentOfFrame = new Map([[F2, TOP]]);
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map([['ctx-top', TOP]]); h._contextsOfFrame = new Map();
  h._heldBackFrames = new Map(); h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  const frame = { id: 2, parent: {}, children: [], currentWindowGlobal: { innerWindowId: 20, isInitialDocument: true } };
  const top = { browserId: 1, parent: null, children: [frame], id: 1, currentWindowGlobal: { innerWindowId: 10 } };
  const lookups = [];
  h._pageTarget = { nameSaidByTheEmbedder: () => '',
      frameIdToBrowsingContext: id => { lookups.push(id); return id === F2 ? frame : top; } };
  h._contentChannel = { frameRootOf: browsingContext => rootOf(browsingContext.id),
      hasOnlyTheMainRoot: () => rootOf(1) === rootOf(2) };
  const barriers = [];
  h._contentPage = { send: (method, params) => method !== 'barrier' ? Promise.resolve({ result: method })
      : new Promise((resolve, reject) => barriers.push({ params, resolve, reject })) };
  const ask = method => h['Runtime.' + method]({ executionContextId: 'ctx-top' }).then(() => log.push('answer'));
  const commit = () => h._onNavigationCommitted({ frameId: F2, navigationId: 'nav-2', url: 'http://b.test/', name: 'n' });
  return { h, log, frame, top, lookups, barriers, ask, commit };
}

const commitLine = 'Page.navigationCommitted ' + F2;

test('1 a commit the process of the frame has not said yet comes before the answer', async () => {
  for (const method of ['evaluate', 'callFunction']) {
    const { log, frame, barriers, ask, commit } = pageHandler();
    frame.currentWindowGlobal = { innerWindowId: 21 };
    ask(method);
    await flush();
    assert.deepEqual(log, [], 'the answer waits');
    assert.equal(barriers.length, 1);
    assert.equal(barriers[0].params.frameId, F2);
    commit();                        // the process of the frame says its commit, then answers the barrier
    barriers[0].resolve();
    await flush();
    assert.deepEqual(log, [commitLine, 'answer']);
    ask(method);
    await flush();
    assert.equal(barriers.length, 1, 'a document that was told asks nothing');
    assert.deepEqual(log, [commitLine, 'answer', 'answer']);
  }
});

test('2 a frame that only navigates, or has its initial document, holds no answer', async () => {
  const { log, frame, barriers, ask, commit } = pageHandler();
  ask('evaluate');                                                   // the initial about:blank
  await flush();
  frame.currentWindowGlobal = { innerWindowId: 21 };
  commit();
  frame.currentWindowGlobal = { innerWindowId: 21 };
  log.length = 0;
  ask('evaluate');                                                   // a navigation is in flight: no new document yet
  await flush();
  assert.deepEqual(log, ['answer']);
  assert.equal(barriers.length, 0);
});

test('3 a process that dies ends the wait', async () => {
  const { log, frame, barriers, ask } = pageHandler();
  frame.currentWindowGlobal = { innerWindowId: 21 };
  ask('evaluate');
  await flush();
  barriers[0].reject(new Error('Failed to find frame with id = ' + F2));
  await flush();
  assert.deepEqual(log, ['answer']);
});

test('4 a frame in the process of the script asks nothing', async () => {
  const { log, frame, barriers, ask } = pageHandler({ rootOf: () => 1 });
  frame.currentWindowGlobal = { innerWindowId: 21 };
  ask('evaluate');
  await flush();
  assert.deepEqual(log, ['answer']);
  assert.equal(barriers.length, 0);
});

test('5 the tree is walked once, and not at all in a page of one process', async () => {
  for (const [rootOf, expected] of [[n => n, [TOP]], [() => 1, []]]) {
    const { h, top, lookups, barriers, ask } = pageHandler({ rootOf });
    for (let id = 3; id < 103; id++) {
      top.children.push({ id, parent: {}, children: [], currentWindowGlobal: { innerWindowId: id, isInitialDocument: true } });
      h._liveFrameIds.add('subframe-' + id);
    }
    ask('evaluate');
    await flush();
    assert.deepEqual(lookups, expected);
    assert.equal(barriers.length, 0);
  }
});

test('6 a document that is never told is asked for once', async () => {
  const { log, frame, barriers, ask } = pageHandler();
  frame.currentWindowGlobal = { innerWindowId: 21 };
  ask('evaluate');
  await flush();
  barriers[0].resolve({ documentInserted: true });       // the parent discarded what the process said: no commit
  await flush();
  ask('evaluate');
  await flush();
  assert.equal(barriers.length, 1);
  assert.deepEqual(log, ['answer', 'answer']);
});

test('7 a document that has no root element yet is asked for again', async () => {
  const { frame, barriers, ask } = pageHandler();
  frame.currentWindowGlobal = { innerWindowId: 21 };
  ask('evaluate');
  await flush();
  barriers[0].resolve({ documentInserted: false });
  await flush();
  ask('evaluate');
  await flush();
  assert.equal(barriers.length, 2);
});
