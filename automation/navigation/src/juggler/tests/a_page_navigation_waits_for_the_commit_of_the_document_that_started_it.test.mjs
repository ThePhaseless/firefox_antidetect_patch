// The request of a navigation a page starts leaves after the commit of the document that started it.
//
// The parent says the request; the process of the document says its commit, and keeps it until its channel is ready.
// A page that navigates from its `load` was told to the client as `request`, then `framenavigated`; the stock order is
// the other one. A request the client has to decide, or a navigation the client asked for, never waits: the process may
// be busy in a script for ever.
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
Helper.prototype.addObserver = () => () => {};
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: { nsIWebNavigation: {} }, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout,
      Services: { io: { newURI: url => ({ url }) }, scriptSecurityManager: { getSystemPrincipal: () => ({}) } } };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations }
      : url.endsWith('NetUtil.sys.mjs') ? { NetUtil: { newURI: url => ({ url }) } }
      : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1';
const flush = async () => { for (let i = 0; i < 20; i++) await Promise.resolve(); };

// A top whose document the parent has and whose process has said nothing yet: its channel is not ready.
function pageHandler() {
  const log = [];
  const h = Object.create(PageHandler.prototype);
  h._droppedFrameIds = new Set(); h._workers = new Map(); h._workersNotToldYet = new Map();
  h._session = { emitEvent: (name, payload) => log.push(name.split('.')[1] + ' ' + (payload.requestId || payload.navigationId || '')) };
  h._reportedFrameIds = new Set([TOP]); h._liveFrameIds = new Set([TOP]); h._parentOfFrame = new Map();
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map(); h._repliesHeld = new Set();
  h._heldBackFrames = new Map(); h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  const top = { browserId: 1, id: 1, parent: null, children: [], currentWindowGlobal: { innerWindowId: 11, isInitialDocument: false },
      embedderElement: { canGoBackIgnoringUserInteraction: true, canGoForward: true }, goBack() {}, goForward() {}, loadURI() {} };
  h._pageTarget = { nameSaidByTheEmbedder: () => '', frameIdToBrowsingContext: () => top,
      linkedBrowser: () => ({ browsingContext: top }), activateAndRun: async () => {} };
  const barriers = [];
  h._contentPage = { send: (method, params) => new Promise((resolve, reject) => barriers.push({ method, params, resolve, reject })) };
  const net = (name, payload) => h._handleNetworkEvent('Network.' + name, payload, TOP);
  const request = (more = {}) => net('requestWillBeSent', { requestId: 'r', navigationId: 'nav-2', url: 'http://a.test/next', ...more });
  // What the process of the first document says, the request of that document being long gone.
  const commit = () => h._onNavigationCommitted({ frameId: TOP, navigationId: 'nav-1', url: 'http://a.test/', name: '' });
  return { h, log, top, barriers, net, request, commit };
}

const COMMIT = 'navigationCommitted nav-1', STARTED = 'navigationStarted nav-2', REQUEST = 'requestWillBeSent r';

test('1 the commit of the document comes before the request of the navigation it starts', async () => {
  const { log, barriers, request, commit } = pageHandler();
  request();
  assert.deepEqual(log, []);
  assert.deepEqual(barriers.map(b => [b.method, b.params.frameId]), [['barrier', TOP]]);
  commit();                                  // at READY the process says its commit, then answers the barrier
  barriers[0].resolve({ documentInserted: true });
  await flush();
  assert.deepEqual(log, [COMMIT, STARTED, REQUEST]);
});

test('2 what follows of the request stays behind it, in order', async () => {
  for (const end of ['requestFinished', 'requestFailed']) {
    const { log, barriers, net, request, commit } = pageHandler();
    request();
    net('responseReceived', { requestId: 'r' });
    net(end, { requestId: 'r', errorCode: 'NS_BINDING_ABORTED' });
    assert.deepEqual(log, []);
    commit();
    barriers[0].resolve({ documentInserted: true });
    await flush();
    assert.deepEqual(log.slice(0, 5), [COMMIT, STARTED, REQUEST, 'responseReceived r', end + ' r']);
  }
});

test('3 a process that goes lets everything out, in order', async () => {
  const { log, barriers, net, request } = pageHandler();
  request();
  net('requestFinished', { requestId: 'r' });
  barriers[0].reject(new Error('Failed to find frame with id = ' + TOP));
  await flush();
  assert.deepEqual(log, [STARTED, REQUEST, 'requestFinished r']);
});

test('4 an intercepted request is told at once, whatever the process does', () => {
  const { log, barriers, request } = pageHandler();
  request({ isIntercepted: true });
  assert.deepEqual(log, [STARTED, REQUEST]);
  assert.equal(barriers.length, 0);
});

test('5 a navigation the client asked for is told at once, whatever the process does', async () => {
  const commands = [['Page.navigate', { frameId: TOP, url: 'http://a.test/next' }], ['Page.goBack', {}], ['Page.goForward', {}], ['Page.reload', {}]];
  for (const [command, params] of commands) {
    const { h, log, barriers, request } = pageHandler();
    await h[command](params);
    request();
    assert.deepEqual(log, [STARTED, REQUEST], command);
    assert.equal(barriers.length, 0, command);
  }
});

test('6 a client navigation lets out first what a navigation of the page had waiting', async () => {
  const { h, log, barriers, request } = pageHandler();
  request();
  await h['Page.goBack']({});
  request({ requestId: 's', navigationId: 'nav-3' });
  assert.deepEqual(log, [STARTED, REQUEST, 'navigationStarted nav-3', 'requestWillBeSent s']);
  barriers[0].resolve({ documentInserted: true });
  await flush();
  assert.equal(log.length, 4, 'nothing is told twice');
});

test('7 a document the client was told of holds nothing', () => {
  const { log, barriers, request, commit } = pageHandler();
  commit();
  log.length = 0;
  request();
  assert.deepEqual(log, [STARTED, REQUEST]);
  assert.equal(barriers.length, 0);
});

test('8 a navigation that changed process is told before its commit, and none stays open', async () => {
  for (const how of ['_onDocumentInserted', '_onDocumentRestored']) {
    const { h, log, top, barriers, request } = pageHandler();
    request();
    top.currentWindowGlobal = { innerWindowId: 21 };       // the barrier follows the new root, which says its commit
    h[how]({ frameId: TOP, url: 'http://a.test/next', name: '' });
    assert.deepEqual(log.slice(0, 2), [STARTED, REQUEST], how);
    assert.match(log.at(-1), /^navigationCommitted /, how);      // a restore says its own start before it
    const told = log.length;
    assert.equal(h._frameNavigations.pendingNavigationId(TOP), undefined, how);
    barriers[0].resolve({ documentInserted: true });
    await flush();
    assert.equal(log.length, told, how);
  }
});

test('9 the commit that was waited for lets the requests out, the answer of the barrier then does nothing', async () => {
  const { h, log, barriers, net, request } = pageHandler();
  net('requestWillBeSent', { requestId: 'd', navigationId: 'nav-1', url: 'http://a.test/', isIntercepted: true });
  log.length = 0;
  request();
  h._onDocumentInserted({ frameId: TOP, url: 'http://a.test/', name: '' });
  assert.deepEqual(log, [COMMIT, STARTED, REQUEST]);
  barriers[0].resolve({ documentInserted: true });
  await flush();
  assert.equal(log.length, 3);
});
