// A commit that is not a new document takes no frame away and releases none (a goto to the same URL lost the innermost frame
// of a-b-a).
//
// The registry tells a commit for a document that a navigation made (`newDocument: true`) and for a document its process
// says the frame has already (FrameNavigations.onFrameKnown, `newDocument: false`: the first about:blank of a tree that is
// born, a page the client attaches to as it is). The client drops the frames below a frame when a new document commits in
// it. A frame that attached while its parent navigated is held back (PageHandler._onFrameSeenByTheParent) and told after the
// commit of that navigation. The second kind of commit was treated as the first: it released the held-back frame, and the
// commit of the navigation that came next dropped it again (_forgetFramesBelow), with nothing left to say it again.
//
// Measured: a goto to the URL the page is already at, on a page of an iframe of another site that holds an iframe of the
// first site (a-b-a), left the innermost frame out of `page.frames`.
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
  h._contentChannel = { frameRootOf: () => 1 };
  h._contentPage = { send: () => new Promise(() => {}) };
  h._onFrameSeenByTheParent({ frameId: TOP, parentFrameId: undefined });
  events.length = 0;
  return { h, events };
}

const names = events => events.map(([name, p]) =>
  name === 'Page.navigationCommitted' ? 'commit ' + p.frameId + ' ' + p.navigationId
    : name === 'Page.frameAttached' ? 'attach ' + p.frameId : name === 'Page.frameDetached' ? 'detach ' + p.frameId : name);

test('a frame that attached while its parent navigates is told after the commit of that navigation, though the parent said its first document in between', () => {
  const { h, events } = pageHandler();
  h._onFrameSeenByTheParent({ frameId: MID, parentFrameId: TOP });
  h._frameNavigations.onDocumentRequest(MID, 'nav-N', 'http://b.test/mid');          // the goto: MID's navigation is in flight
  h._onFrameSeenByTheParent({ frameId: INNER, parentFrameId: MID });                   // held back: its parent navigates
  assert.deepEqual(names(events), ['attach ' + MID, 'Page.navigationStarted']);
  // the process of MID says the document it has (an about:blank no navigation made), then the document of the navigation
  h._frameNavigations.onFrameKnown(MID, { url: 'about:blank', name: '' });
  assert.deepEqual(names(events).filter(n => n.startsWith('attach ' + INNER)), [], 'the commit of a document MID has already releases nothing');
  h._frameNavigations.onDocumentInserted(MID, 'http://b.test/mid', '', 'nav-N');
  const told = names(events);
  assert.equal(told.filter(n => n === 'attach ' + INNER).length, 1, 'told once: ' + told.join(', '));
  assert.ok(told.indexOf('attach ' + INNER) > told.indexOf('commit ' + MID + ' nav-N'), 'after the commit that drops the frames below MID');
  assert.ok(!told.includes('detach ' + INNER));
  assert.ok(h._liveFrameIds.has(INNER), 'and the handler keeps it: the frame is there');
});

test('the commit of a document the frame has already takes no frame away, and the client is not told the flag', () => {
  const { h, events } = pageHandler();
  h._onFrameSeenByTheParent({ frameId: MID, parentFrameId: TOP });
  h._onFrameSeenByTheParent({ frameId: INNER, parentFrameId: MID });
  events.length = 0;
  h._onNavigationCommitted({ frameId: MID, navigationId: undefined, url: 'about:blank', name: '', newDocument: false });
  assert.ok(h._liveFrameIds.has(INNER), 'INNER stays');
  assert.deepEqual(events.map(([name]) => name), ['Page.navigationCommitted']);
  assert.ok(!('newDocument' in events[0][1]), 'the flag is the handler\'s');
  h._onNavigationCommitted({ frameId: MID, navigationId: 'nav-2', url: 'http://b.test/mid', name: '', newDocument: true });
  assert.ok(!h._liveFrameIds.has(INNER), 'a new document takes the frames of the old one');
});

// The commit above releases the frames held below it, but one whose own parent still navigates stays held until that
// parent commits. Measured: run 47365181687 (Windows), the 12th goto of a-b-a to the address the page was at left two
// frames in `page.frames` for 30 s. The innermost frame attached while the top and the middle frame both navigated; the
// commit of the top told it with the middle frame, the commit of the middle frame then dropped it in the client
// (_forgetFramesBelow), and it was never said again.
test('a frame held below a frame that still navigates is told after the commit of its own parent, not of the one above', () => {
  const { h, events } = pageHandler();
  h._frameNavigations.onDocumentRequest(TOP, 'nav-T', 'http://a.test/a-b-a');      // the goto: the top navigates
  h._onFrameSeenByTheParent({ frameId: MID, parentFrameId: TOP });                   // held: its parent navigates
  h._frameNavigations.onDocumentRequest(MID, 'nav-M', 'http://b.test/mid');          // and it navigates too
  h._onFrameSeenByTheParent({ frameId: INNER, parentFrameId: MID });                 // held: its parent is held and navigates
  h._frameNavigations.onDocumentInserted(TOP, 'http://a.test/a-b-a', '', 'nav-T');
  let told = names(events);
  assert.ok(told.includes('attach ' + MID), 'the commit of the top tells MID: ' + told.join(', '));
  assert.ok(!told.includes('attach ' + INNER), 'but not INNER, whose parent still navigates: ' + told.join(', '));
  h._frameNavigations.onDocumentInserted(MID, 'http://b.test/mid', '', 'nav-M');
  told = names(events);
  assert.equal(told.filter(n => n === 'attach ' + INNER).length, 1, 'told once: ' + told.join(', '));
  assert.ok(told.indexOf('attach ' + INNER) > told.indexOf('commit ' + MID + ' nav-M'), 'after the commit of MID that drops the frames below it');
  assert.ok(h._liveFrameIds.has(INNER), 'and the handler keeps it: the frame is there');
});
