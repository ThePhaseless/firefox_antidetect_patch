// A navigation that is cut ends, and the ready a page owes to it is told once, whichever side says the cut and in whatever order
// (PageHandler._payReady, FrameNavigations.onDocumentRequestFailed / onNavigationAborted / onDocumentRequestEnded / onCutConfirmed).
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
  const barriers = [];
  h._contentPage = { send: (method, params) => new Promise((resolve, reject) => barriers.push({ method, params, resolve, reject })), dispose() {} };
  h._onFrameSeenByTheParent({ frameId: TOP, parentFrameId: undefined });
  h._isPageReady = false;
  events.length = 0;
  return { h, events, barriers };
}

const names = events => events.map(([name, p]) => name === 'Page.navigationCommitted' ? 'commit ' + p.frameId : name);

// The cut of a navigation reaches the registry by two roads (the parent's request, the content process's STOP), in either order:
//   parent cut        the parent's NetworkObserver says the last request of the document was cut: ended at once if the response
//                     had not begun (onDocumentRequestFailed), else held behind a barrier through the channel of the process
//                     that holds the frame, and ended when it comes back, answered or refused (onCutConfirmed)
//   content cut       the process says NS_BINDING_ABORTED (a 204/205, window.stop()): while the parent still carries the request
//                     it is kept (onNavigationAborted), and the end of that request decides (onDocumentRequestEnded, held behind
//                     the barrier like a cut); if the request ended before, it ends at once
//   content error     the process says any other status (a download retargeted, a refusal): ended at once
// Every order of the pieces of each scenario, with `pageReady` among them, ends the navigation and tells `Page.ready` exactly
// once, after the abort; the barrier is answered, or refused, at the end.

const ROAD = {
  'parent cut, response not begun': ['parent cut'],
  'parent cut, response begun': ['parent cut held'],
  'content cut, then the request finishes': ['content cut', 'request finished'],
  'content cut, then the request fails otherwise': ['content cut', 'request failed'],
  'content cut, then the parent cuts': ['content cut', 'parent cut'],
  'content cut, then the parent cuts after the response began': ['content cut', 'parent cut held'],
  'content error': ['content error'],
};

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

const flush = async () => { for (let i = 0; i < 10; i++) await Promise.resolve(); };

test('a navigation cut by the parent, by the content process, or by both, in any order, ends and pays the ready once', async () => {
  let runs = 0;
  for (const [scenario, pieces] of Object.entries(ROAD)) {
    for (const order of permutations([...pieces, 'page ready'])) {
      for (const answer of ['answered', 'refused']) {
        runs++;
        const { h, events, barriers } = pageHandler();
        h._frameNavigations.onDocumentRequest(TOP, 'nav-1', 'http://popup.test/');
        events.length = 0;
        const steps = {
          'page ready': () => h._onPageReady({ frameId: TOP }),
          'parent cut': () => h._handleNetworkEvent('Network.requestFailed',
              { requestId: 'r1', errorCode: 'NS_BINDING_ABORTED', navigationId: 'nav-1', documentResponded: false }, TOP),
          'parent cut held': () => h._handleNetworkEvent('Network.requestFailed',
              { requestId: 'r1', errorCode: 'NS_BINDING_ABORTED', navigationId: 'nav-1', documentResponded: true }, TOP),
          'content cut': () => h._frameNavigations.onNavigationAborted(TOP, 'nav-1', 'NS_BINDING_ABORTED', { browsingContextId: 1, childId: 1 }),
          'content error': () => h._frameNavigations.onNavigationAborted(TOP, 'nav-1', 'NS_ERROR_NET_RESET', { browsingContextId: 1, childId: 1 }),
          'request finished': () => h._handleNetworkEvent('Network.requestFinished', { requestId: 'r1', documentEnded: 'nav-1' }, TOP),
          'request failed': () => h._handleNetworkEvent('Network.requestFailed',
              { requestId: 'r1', errorCode: 'NS_ERROR_NET_RESET', documentEnded: 'nav-1' }, TOP),
        };
        for (const op of order)
          steps[op]();
        await flush();
        for (const barrier of barriers.splice(0)) {
          if (answer === 'answered')
            barrier.resolve(undefined);
          else
            barrier.reject(new Error('Failed to find frame with id = ' + barrier.params.frameId));
        }
        await flush();
        const label = scenario + ' / ' + order.join(' > ') + ' / barrier ' + answer + ' -> ' + names(events).join(', ');
        const told = names(events);
        assert.equal(h._frameNavigations.pendingNavigationId(TOP), undefined, 'the navigation ended: ' + label);
        assert.equal(told.filter(n => n === 'Page.navigationAborted').length, 1, 'ended once: ' + label);
        assert.equal(told.filter(n => n === 'Page.ready').length, 1, 'the ready is told once: ' + label);
        assert.ok(told.indexOf('Page.ready') > told.indexOf('Page.navigationAborted'), 'after the abort: ' + label);
      }
    }
  }
  assert.equal(runs, 60);
});
