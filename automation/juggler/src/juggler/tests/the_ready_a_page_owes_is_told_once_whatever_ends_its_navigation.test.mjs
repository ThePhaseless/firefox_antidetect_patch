// `Page.ready` that a page owes to the document in flight is told exactly once, whatever ends the navigation, or never when the
// page closes first (the_ready_of_a_page_waits_for_the_document_in_flight: the debt).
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
  h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [], dispose() {} };
  h._hitWaiters = new Set(); h._landingVerdicts = new Map(); h._pendingEventWatchers = new Set(); h._eventListeners = [];
  h._pageTarget = { dialogs: () => [], frameIdToBrowsingContext: id => ({ id: Number(id.split('-')[1]) }) };
  h._contentChannel = { frameRootOf: () => 1 };
  h._contentPage = { send: () => new Promise(() => {}), dispose() {} };
  h._onFrameSeenByTheParent({ frameId: TOP, parentFrameId: undefined });
  h._isPageReady = false;
  events.length = 0;
  return { h, events };
}

const names = events => events.map(([name, p]) => name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : name);

// Every navigation the registry holds pending ends with an event the ready owed to it can see. The ends, read in the engine
// (each is a way the navigation of a frame ends in FrameNavigations, which PageHandler._payReady listens to):
//   commit       a document of the navigation appears (onDocumentInserted -> commit): a normal load, a restore
//   abort        the parent's request of the document is cut (NetworkObserver, `navigationId` of a cut -> onDocumentRequestFailed):
//                a 204/205 (nsURILoader.cpp:132, the request is cancelled with NS_BINDING_ABORTED), window.stop(), a replaced load
//   download     the process says the document was retargeted (DocumentLoadListener: NS_BINDING_RETARGETED, DocumentChannel.cpp:139-150,
//                nsDocLoader.cpp:673 -> FrameTree.onStateChange -> onNavigationAborted), also a refusal (CSP, blocked, no content)
//   detach       the frame goes (the handler's own end, which also forgets the registry's state)
//   close        the page is closed: nothing is owed to nobody
// A refusal before any channel (a restricted port, DoURILoad failing) ends through `_onNavigationFailed` into the same abort.
// The test: every order of the six events, `pageReady` among them, ends with `Page.ready` told exactly once, or never when the
// page was closed before the debt could be paid. No timer, no end that the model does not name.

const OPS = ['page ready', 'commit', 'abort', 'download', 'detach', 'close'];
const ENDS = ['commit', 'abort', 'download', 'detach'];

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

test('every order of page ready, commit, abort, download, detach and close tells Page.ready once, or never when the page closed first', async () => {
  const orders = permutations(OPS);
  assert.equal(orders.length, 720);
  for (const order of orders) {
    const { h, events } = pageHandler();
    h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');            // the popup's document is being loaded
    events.length = 0;
    let closing = Promise.resolve();
    const steps = {
      'page ready': () => h._onPageReady({ frameId: TOP }),
      'commit': () => h._frameNavigations.onDocumentInserted(TOP, 'http://popup.test/', '', 'nav-1'),
      'abort': () => h._handleNetworkEvent('Network.requestFailed',
          { requestId: 'r1', errorCode: 'NS_BINDING_ABORTED', navigationId: 'nav-1', documentResponded: false }, TOP),
      'download': () => h._frameNavigations.onNavigationAborted(TOP, 'nav-1', 'NS_BINDING_RETARGETED'),
      'detach': () => h._onFrameDetached(TOP),
      'close': () => { closing = h.dispose(); },
    };
    for (const op of order)
      steps[op]();
    await closing;
    const label = order.join(' > ') + ' -> ' + names(events).join(', ');
    const at = op => order.indexOf(op);
    const firstEnd = Math.min(...ENDS.map(at));
    const expected = at('close') < Math.max(at('page ready'), firstEnd) ? 0 : 1;
    assert.equal(names(events).filter(n => n === 'Page.ready').length, expected, label);
    // the commit is told before the ready it was owed to
    if (expected && at('page ready') < at('commit') && at('commit') === firstEnd && names(events).includes('commit ' + TOP))
      assert.ok(names(events).indexOf('commit ' + TOP) < names(events).indexOf('Page.ready'), label);
  }
});
