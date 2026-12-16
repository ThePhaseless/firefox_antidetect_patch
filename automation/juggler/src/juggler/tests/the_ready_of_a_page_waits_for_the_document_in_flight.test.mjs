// `Page.ready` of a page whose document is still being loaded leaves after the commit of that document.
//
// The content process of a popup says `pageReady` and then `frameDocumentInserted` of its main frame (the order of its
// requests in a Windows trace: `pageReady` 7, `frameDocumentInserted` 8), and the parent turns them into two tasks:
// `Page.ready` at m=840.40111 and `Page.navigationCommitted` at m=840.40126. The client's `settle_events` ran between them
// and read the popup's url as about:blank. A frame whose navigation is in flight owes its `Page.ready` to the commit of
// that document (PageHandler._onPageReady): it leaves right after the next commit of the frame, or after the end of the
// navigation when it ends with no commit, or when the frame is dropped; with no document in flight it leaves at once.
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

const TOP = 'mainframe-1';

// A page with its top announced. Every frame is in the process of the top, so a commit needs no name from an embedder.
function pageHandler() {
  const events = [];
  const h = Object.create(PageHandler.prototype);
  h._workersNotToldYet = new Map();
  h._workers = new Map();
  h._droppedFrameIds = new Set();
  h._restoreBeingSaid = false;
  h._session = { emitEvent: (name, payload) => events.push([name, payload === undefined ? undefined : plain(payload)]) };
  h._reportedFrameIds = new Set();
  h._liveFrameIds = new Set();
  h._parentOfFrame = new Map();
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map();
  h._eventsAfterName = new Map(); h._heldBackFrames = new Map();
  h._pageNetwork = { onMainFrameNavigationCommitted() {} }; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  h._pageTarget = { dialogs: () => [], frameIdToBrowsingContext: id => ({ id: Number(id.split('-')[1]) }) };
  h._contentChannel = { frameRootOf: () => 1 };
  h._contentPage = { send: () => new Promise(() => {}) };
  h._onFrameSeenByTheParent({ frameId: TOP, parentFrameId: undefined });
  h._isPageReady = false;
  events.length = 0;
  return { h, events };
}

const names = events => events.map(([name, p]) => name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : name);
const probe = () => Promise.resolve().then(() => Promise.resolve());       // a task of the parent runs between the two

test('the ready of a popup whose document is in flight comes after the commit of that document, though pageReady came first', async () => {
  const { h, events } = pageHandler();
  h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');           // the popup's address is requested
  events.length = 0;
  h._onPageReady({ frameId: TOP });
  await probe();
  assert.deepEqual(names(events), [], 'the client reads nothing between the two tasks: the ready is owed');
  assert.equal(h._isPageReady, false);
  h._frameNavigations.onDocumentInserted(TOP, 'http://popup.test/', '', 'nav-1');
  assert.deepEqual(names(events), ['commit ' + TOP, 'Page.ready'], 'the commit first');
  assert.equal(h._isPageReady, true);
});

test('the ready of a page with no document in flight leaves at once', () => {
  const { h, events } = pageHandler();
  h._onPageReady({ frameId: TOP });
  assert.deepEqual(names(events), ['Page.ready']);
  h._onPageReady({ frameId: undefined });
  assert.deepEqual(names(events), ['Page.ready', 'Page.ready'], 'and a ready with no frame named too');
});

test('the ready is paid once, by the first commit of the frame, and not owed again', () => {
  const { h, events } = pageHandler();
  h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');
  h._onPageReady({ frameId: TOP });
  h._frameNavigations.onDocumentInserted(TOP, 'http://popup.test/', '', 'nav-1');
  h._frameNavigations.onDocumentRequest(TOP, 'nav-2', 'http://popup.test/next');
  h._frameNavigations.onDocumentInserted(TOP, 'http://popup.test/next', '', 'nav-2');
  assert.deepEqual(names(events).filter(n => n === 'Page.ready').length, 1);
});

test('a navigation that ends with no commit pays the ready after its abort, and one that is replaced keeps it owed', () => {
  const { h, events } = pageHandler();
  h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');
  h._onPageReady({ frameId: TOP });
  h._frameNavigations.onNavigationAborted(TOP, 'nav-1', 'NS_ERROR_NET_RESET');
  assert.deepEqual(names(events), ['Page.navigationStarted', 'Page.navigationAborted', 'Page.ready']);

  const second = pageHandler();
  second.h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');
  second.h._onPageReady({ frameId: TOP });
  second.h._frameNavigations.onDocumentRequest(TOP, 'nav-2', 'http://popup.test/other');       // a newer navigation takes over
  assert.ok(!names(second.events).includes('Page.ready'));
  second.h._frameNavigations.onDocumentInserted(TOP, 'http://popup.test/other', '', 'nav-2');
  assert.deepEqual(names(second.events).slice(-2), ['commit ' + TOP, 'Page.ready']);
});

test('a frame the lifecycle drops does not keep the ready it owed', () => {
  const { h, events } = pageHandler();
  h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');
  h._onPageReady({ frameId: TOP });
  h._dropBufferedFrameEvents(TOP);
  assert.ok(names(events).includes('Page.ready'));
});
