// A commit that is not a new document ends no worker (PageHandler._commitNow, `newDocument`).
//
// The workers of the frames below a frame end when a new document commits in it: the client drops those frames, and a worker
// told ended after the commit named a frame the client no longer has. A document the frame is said to have already
// (FrameNavigations.onFrameKnown, `newDocument: false`) takes no frame away, so its workers stay. A same-document navigation
// (pushState, a fragment) makes no commit event in the registry at all (onSameDocumentNavigation only follows the address,
// PageHandler `pageSameDocumentNavigation`), so it never ended a worker; the second test pins that.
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
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: {}, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations } : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1', MID = 'subframe-2', INNER = 'subframe-3';

// A page with its top announced. Every frame is in the process of the top, so a commit needs no name from an embedder.
function pageHandler() {
  const events = [];
  const h = Object.create(PageHandler.prototype);
  h._workersNotToldYet = new Map();
  h._workers = new Map();
  h._droppedFrameIds = new Set();
  h._restoreBeingSaid = false;
  h._session = { emitEvent: (name, payload) => events.push([name, plain(payload)]) };
  h._reportedFrameIds = new Set();
  h._liveFrameIds = new Set();
  h._parentOfFrame = new Map();
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map();
  h._eventsAfterName = new Map(); h._heldBackFrames = new Map();
  h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  h._pageTarget = { frameIdToBrowsingContext: id => ({ id: Number(id.split('-')[1]) }) };
  h._contentChannel = { frameRootOf: () => 1, connect: () => ({ send: async () => {}, dispose() {} }), register: () => () => {} };
  h._contentPage = { send: () => new Promise(() => {}) };
  h._onFrameSeenByTheParent({ frameId: TOP, parentFrameId: undefined });
  events.length = 0;
  return { h, events };
}

const told = events => events.map(([name, p]) =>
  name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : p && p.workerId ? name + ' ' + p.workerId : name);

// A page of a top, MID below it and INNER below MID, with a worker in INNER announced.
function pageWithAWorker() {
  const { h, events } = pageHandler();
  h._onFrameSeenByTheParent({ frameId: MID, parentFrameId: TOP });
  h._onFrameSeenByTheParent({ frameId: INNER, parentFrameId: MID });
  h._onWorkerCreated({ workerId: 'w1', frameId: INNER, url: 'http://c.test/w.js' });
  assert.deepEqual(told(events).filter(n => n.startsWith('Page.worker')), ['Page.workerCreated w1']);
  events.length = 0;
  return { h, events };
}

test('a commit of a document the frame has already (newDocument false) ends no worker below it; the next new document does', () => {
  const { h, events } = pageWithAWorker();
  h._frameNavigations.onFrameKnown(MID, { url: 'http://b.test/mid', name: '', navigationId: 'nav-4' });
  assert.deepEqual(told(events), ['commit ' + MID], 'the document is told again, nothing is taken from it');
  assert.ok(h._workers.has('w1'), 'the worker is still announced');
  assert.ok(h._liveFrameIds.has(INNER));
  // a document a navigation makes replaces the frame's: the workers of the frames below it end first, then the commit
  h._frameNavigations.onDocumentRequest(MID, 'nav-5', 'http://b.test/next');
  events.length = 0;
  h._frameNavigations.onDocumentInserted(MID, 'http://b.test/next', '', 'nav-5');
  assert.deepEqual(told(events), ['Page.workerDestroyed w1', 'commit ' + MID]);
  assert.ok(!h._workers.has('w1'));
});

test('a same-document navigation (pushState, a fragment) makes no commit and ends no worker (pinned: the old code did not either)', () => {
  const { h, events } = pageHandler();
  h._onFrameSeenByTheParent({ frameId: MID, parentFrameId: TOP });
  h._frameNavigations.onDocumentRequest(MID, 'nav-4', 'http://b.test/mid');
  h._frameNavigations.onDocumentInserted(MID, 'http://b.test/mid', '', 'nav-4');
  h._onFrameSeenByTheParent({ frameId: INNER, parentFrameId: MID });
  h._onWorkerCreated({ workerId: 'w1', frameId: INNER, url: 'http://c.test/w.js' });
  events.length = 0;
  // PageHandler.js, the `pageSameDocumentNavigation` handler: the registry only follows the address, and the client is told
  // `Page.sameDocumentNavigation`; the registry has no commit event for it (FrameNavigations.onSameDocumentNavigation)
  h._frameNavigations.onSameDocumentNavigation(MID, 'http://b.test/mid#section');
  h._emitFrameKeyed('Page.sameDocumentNavigation', { frameId: MID, url: 'http://b.test/mid#section' }, MID);
  assert.deepEqual(told(events), ['Page.sameDocumentNavigation']);
  assert.ok(h._workers.has('w1'));
  assert.equal(h._frameNavigations.lastDocument(MID).url, 'http://b.test/mid#section', 'the address a restore says follows it');
});
