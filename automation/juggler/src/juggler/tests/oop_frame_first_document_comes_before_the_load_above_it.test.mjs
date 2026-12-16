// The load of a frame waits for what the processes below it have already said (firefox-62, Fission, strategy 1; the
// barrier since firefox-70).
//
// Measured on candidate #5 (Linux, the bench's test_the_frames_have_their_urls_when_goto_returns): 1 run in 50, right after
// `page.goto(..., wait_until="load")` the iframe of another site was in `page.frames` with an EMPTY url. The `load` of the
// top comes from the process of the top; the document of the iframe is relayed by the iframe's own process; the two
// channels are not ordered, and the `load` reached the parent first.
//
// In the page, a document's `load` does not fire while an iframe of another process is in its initial load, and the process
// of the iframe says the document of the iframe before the `load` of the iframe. So what the parent needs is what that
// process said before the `load` came: a barrier sent to the process and answered on its channel, after what it queued.
// The `load` of a frame is told when each process below it has answered, or cannot (the root is gone, the actor was
// destroyed, the frame is gone). No time is waited for, and no frame's state decides: a relay that is never told (a frame
// the registry dropped) cannot hold the load.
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
const plain = x => JSON.parse(JSON.stringify(x));

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } }, Ci: {}, ChromeUtils: { importESModule: () => ({}) },
}, ['Helper']);
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);

function pageHandler() {
  const scope = { Components: { classes: {}, interfaces: {}, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations } : new Proxy(function () {}, { get: () => class {} }) };
  const { PageHandler } = load('protocol/PageHandler.js', scope, ['PageHandler']);
  const events = [];
  const h = Object.create(PageHandler.prototype);
  h._workersNotToldYet = new Map();
  h._workers = new Map();
  h._droppedFrameIds = new Set();
  h._restoreBeingSaid = false;
  h._session = { emitEvent: (name, payload) => events.push([name, plain(payload)]) };
  h._reportedFrameIds = new Set(['mainframe-1', 'subframe-2', 'subframe-3']);
  h._liveFrameIds = new Set(['mainframe-1', 'subframe-2', 'subframe-3']);
  // the page: a top, an iframe of another site below it, and an iframe of that one
  h._parentOfFrame = new Map([['subframe-2', 'mainframe-1'], ['subframe-3', 'subframe-2']]);
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map();
  h._eventsAfterName = new Map(); h._heldBackFrames = new Map();
  h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  const names = [];
  h._pageTarget = { frameIdToBrowsingContext: id => ({ id: Number(id.split('-')[1]) }) };
  h._contentChannel = { frameRootOf: browsingContext => browsingContext.id };      // each is a root of its own process
  // what the handler asks of the processes: the name of an <iframe> (`frameName`) and the barrier a `load` waits behind
  const barriers = [];
  h._contentPage = { send: (method, params) => new Promise((resolve, reject) =>
    (method === 'barrier' ? barriers : names).push({ frameId: params.childFrameId ?? params.frameId, resolve, reject })) };
  return { h, events, names, barriers };
}

const told = events => events.map(([name, p]) =>
  name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : name === 'Page.eventFired' ? p.name + ' ' + p.frameId : name);
const settle = () => new Promise(resolve => setTimeout(resolve, 0));


test('the load of the top waits for the first document of an iframe whose relay has not come yet', async () => {
  const { h, events, names, barriers } = pageHandler();
  // the parent sees the request of the iframe's document; then the top's process says `load`, before the iframe's process
  // has relayed the document
  h._frameNavigations.onDocumentRequest('subframe-2', 'nav-2', 'http://b.test/mid');
  h._emitFrameKeyed('Page.eventFired', { frameId: 'mainframe-1', name: 'load' }, 'mainframe-1');
  assert.deepEqual(told(events), ['Page.navigationStarted'], 'the load of the top waits: its barrier is not answered');
  assert.deepEqual(barriers.map(b => b.frameId), ['subframe-2', 'subframe-3'], 'one barrier to each process below');
  // the iframe's process relays the document, then answers the barrier
  h._frameNavigations.onDocumentInserted('subframe-2', 'http://b.test/mid', '', 'nav-2');
  for (const barrier of barriers)
    barrier.resolve(undefined);
  names[0].resolve({ name: 'f' });
  await settle();
  assert.deepEqual(told(events), ['Page.navigationStarted', 'commit subframe-2', 'load mainframe-1']);
});

test('the load of the top waits for a frame two down, and what the top says after its load stays behind it', async () => {
  const { h, events, names, barriers } = pageHandler();
  h._frameNavigations.onDocumentRequest('subframe-3', 'nav-3', 'http://c.test/leaf');
  h._emitFrameKeyed('Page.eventFired', { frameId: 'mainframe-1', name: 'load' }, 'mainframe-1');
  h._emitFrameKeyed('Page.navigationStarted', { frameId: 'mainframe-1', navigationId: 'nav-9' }, 'mainframe-1');
  assert.deepEqual(told(events), ['Page.navigationStarted'], 'only the start of the leaf');
  h._frameNavigations.onDocumentInserted('subframe-3', 'http://c.test/leaf', '', 'nav-3');
  for (const barrier of barriers)
    barrier.resolve(undefined);
  names[0].resolve({ name: '' });
  await settle();
  assert.deepEqual(told(events), ['Page.navigationStarted', 'commit subframe-3', 'load mainframe-1', 'Page.navigationStarted']);
});

test('a barrier that is refused (the root is gone, the actor was destroyed) lets the load of the top go, as one that is answered does', async () => {
  for (const end of ['answered', 'refused']) {
    const { h, events, barriers } = pageHandler();
    h._frameNavigations.onDocumentRequest('subframe-2', 'nav-2', 'http://b.test/mid');
    h._emitFrameKeyed('Page.eventFired', { frameId: 'mainframe-1', name: 'load' }, 'mainframe-1');
    assert.ok(!told(events).includes('load mainframe-1'), end);
    for (const barrier of barriers) {
      if (end === 'answered')
        barrier.resolve(undefined);
      else
        barrier.reject(new Error('Failed to find frame with id = ' + barrier.frameId));
    }
    await settle();
    assert.ok(told(events).includes('load mainframe-1'), end + ': ' + told(events).join(', '));
  }
});

test('an iframe that went, or whose first load was refused, does not keep the load of the top: only the barrier does', async () => {
  for (const end of ['detach', 'refuse']) {
    const { h, events, barriers } = pageHandler();
    h._frameNavigations.onDocumentRequest('subframe-2', 'nav-2', 'http://b.test/mid');
    h._emitFrameKeyed('Page.eventFired', { frameId: 'mainframe-1', name: 'load' }, 'mainframe-1');
    if (end === 'detach')
      h._onFrameDetached('subframe-2');
    else {
      h._frameNavigations.onNavigationAborted('subframe-2', 'nav-2', 'NS_BINDING_ABORTED');
      h._frameNavigations.onDocumentRequestFailed('subframe-2', 'nav-2', 'NS_BINDING_ABORTED', false);   // and cut in the parent, which carried it
    }
    assert.ok(!told(events).includes('load mainframe-1'), end + ': the barrier was sent before, and is not answered');
    for (const barrier of barriers)
      barrier.resolve(undefined);
    await settle();
    assert.ok(told(events).includes('load mainframe-1'), end + ': ' + told(events).join(', '));
  }
});

test('an iframe that had its first document and is navigated again does not hold the next load of the top beyond its barrier', async () => {
  const { h, events, names, barriers } = pageHandler();
  h._frameNavigations.onDocumentRequest('subframe-2', 'nav-2', 'http://b.test/mid');
  h._frameNavigations.onDocumentInserted('subframe-2', 'http://b.test/mid', '', 'nav-2');
  names[0].resolve({ name: 'f' });
  await settle();
  h._frameNavigations.onDocumentRequest('subframe-2', 'nav-5', 'http://b.test/next');
  events.length = 0;
  h._emitFrameKeyed('Page.eventFired', { frameId: 'mainframe-1', name: 'load' }, 'mainframe-1');
  assert.deepEqual(told(events), [], 'the barrier is asked');
  for (const barrier of barriers)
    barrier.resolve(undefined);
  await settle();
  assert.deepEqual(told(events), ['load mainframe-1']);
});
