// A navigation of the client stops the page's navigation in flight before it loads.
//
// The parent cancels the page's navigation only when the content process gets the client's load. Answered before that,
// it changes the process of the tab under that load, which dies: NS_BINDING_ABORTED, told to the client.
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
let navigationStarted = () => {};
Helper.prototype.addObserver = callback => { navigationStarted = callback; return () => {}; };
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: { nsIWebNavigation: { STOP_NETWORK: 1 } }, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout,
      Services: { io: { newURI: url => ({ url }) }, scriptSecurityManager: { getSystemPrincipal: () => ({}) } } };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations }
      : url.endsWith('NetUtil.sys.mjs') ? { NetUtil: { newURI: url => ({ url, hasRef: url.includes('#'), equalsExceptRef: () => true }) } }
      : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1';
const flush = async () => { for (let i = 0; i < 20; i++) await Promise.resolve(); };

// A top whose document the parent has and whose process has said nothing yet: its channel is not ready.
function pageHandler() {
  const log = [], calls = [], children = [];
  let loads = 100;
  const h = Object.create(PageHandler.prototype);
  h._droppedFrameIds = new Set(); h._workers = new Map(); h._workersNotToldYet = new Map();
  h._session = { emitEvent: (name, payload) => log.push(name.split('.')[1] + ' ' + (payload.requestId || payload.navigationId || '')) };
  h._reportedFrameIds = new Set([TOP]); h._liveFrameIds = new Set([TOP]); h._parentOfFrame = new Map();
  h._frameEventsBeforeFrame = new Map(); h._contextFrame = new Map(); h._contextsOfFrame = new Map(); h._repliesHeld = new Set();
  h._heldBackFrames = new Map(); h._pageNetwork = null; h._frameLifecycle = { reannounceBelow() {}, framesBelow: () => [] };
  h._frameNavigations = new FrameNavigations(h._onFrameNavigationEvent.bind(h));
  const top = { browserId: 1, id: 1, parent: null, children: [], currentWindowGlobal: { innerWindowId: 11, isInitialDocument: false },
      embedderElement: { canGoBackIgnoringUserInteraction: true, canGoForward: true }, goBack() {}, goForward() {},
      loadURI() { calls.push('load'); navigationStarted(top, '', String(++loads)); },
      stop(flags) { calls.push('stop ' + flags); },
      getAllBrowsingContextsInSubtree: () => [top, ...children] };
  h._pageTarget = { nameSaidByTheEmbedder: () => '', frameIdToBrowsingContext: () => top,
      linkedBrowser: () => ({ browsingContext: top }), activateAndRun: async () => {} };
  const barriers = [];
  h._contentPage = { send: (method, params) => new Promise((resolve, reject) => barriers.push({ method, params, resolve, reject })) };
  const net = (name, payload) => h._handleNetworkEvent('Network.' + name, payload, TOP);
  const request = (more = {}) => net('requestWillBeSent', { requestId: 'r', navigationId: 'nav-2', url: 'http://a.test/next', ...more });
  // What the process of the first document says, the request of that document being long gone.
  const commit = () => h._onNavigationCommitted({ frameId: TOP, navigationId: 'nav-1', url: 'http://a.test/', name: '' });
  return { h, log, top, calls, children, barriers, net, request, commit };
}

const goto = (h, url = 'http://a.test/client') => h['Page.navigate']({ frameId: TOP, url });

// The page of a document the client was told of starts a navigation: nav-2 is in flight.
function inFlight() {
  const page = pageHandler();
  page.commit();
  page.request();
  assert.equal(page.h._frameNavigations.pendingNavigationId(TOP), 'nav-2');
  return page;
}

test('1 the navigation of the page is stopped, and then the client loads', async () => {
  const { h, calls } = inFlight();
  goto(h);
  await flush();
  assert.deepEqual(calls, ['stop 1', 'load']);
});

test('2 with nothing in flight nothing is stopped', async () => {
  const { h, calls, commit } = pageHandler();
  commit();
  goto(h);
  await flush();
  assert.deepEqual(calls, ['load']);
});

test('3 a navigation of the client in flight is left as it was', async () => {
  for (const command of ['Page.navigate', 'Page.goBack', 'Page.goForward', 'Page.reload']) {
    const { h, calls, commit, request } = pageHandler();
    commit();
    h[command]({ frameId: TOP, url: 'http://a.test/first' });
    await flush();
    request();
    assert.equal(h._frameNavigations.pendingNavigationId(TOP), 'nav-2', command);
    calls.length = 0;
    goto(h);
    await flush();
    assert.deepEqual(calls, ['load'], command);
  }
});

test('4 a load of the client that no request has named yet is its own too', async () => {
  const { h, calls, commit } = pageHandler();
  commit();
  goto(h);
  await flush();
  const own = 'nav-101';
  h._frameNavigations.onContentNavigationStarted(TOP, own);
  calls.length = 0;
  goto(h);
  await flush();
  assert.deepEqual(calls, ['load']);
});

test('5 a navigation handed to the download handler is left', async () => {
  const { h, calls } = inFlight();
  h._leaveNavigation(h._frameNavigations.pendingNavigationId(TOP));
  goto(h);
  await flush();
  assert.deepEqual(calls, ['load']);
});

// The same case from the event itself: the interceptor of the registry emits it, the listener the constructor of
// PageHandler registers takes it. No download options: the client is told of no download, the navigation is left all the same.
test('5b a download the handler takes is told by its own frame, and leaves that frame\'s navigation only', () => {
  class EventEmitter {
    constructor() { this.listeners = new Map(); }
    on(name, listener) { this.listeners.set(name, [...(this.listeners.get(name) || []), listener]); }
    off() {}
    once() {}
    emit(name, ...args) { for (const listener of this.listeners.get(name) || []) listener(name, ...args); }
  }
  class Channel { QueryInterface() { return this; } }
  const modules = { 'resource://gre/modules/EventEmitter.sys.mjs': { EventEmitter } };
  const { Helper } = load('Helper.js', {
    Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } }, Ci: {}, Services: {},
    ChromeUtils: { importESModule: url => modules[url] || {} },
  }, ['Helper']);
  Helper.prototype.addObserver = () => () => {};
  const any = new Proxy(function () {}, { get: () => any });
  const { DownloadInterceptor, PageTarget } = load('TargetRegistry.js', {
    Ci: { nsIChannel: Channel }, Cc: {}, Components: { results: {} }, Services: {}, dump: () => {},
    ChromeUtils: { generateQI: () => () => {},
        importESModule: url => url.endsWith('Helper.js') ? { Helper } : new Proxy({}, { get: () => any }) },
  }, ['DownloadInterceptor', 'PageTarget']);
  const helper = new Helper();
  const network = {};
  helper.decorateAsEventEmitter(network);
  const stubs = {
    Helper: { Helper, EventWatcher: class {} },
    FrameNavigations: { FrameNavigations },
    FrameLifecycle: { FrameLifecycle: class { constructor() { helper.decorateAsEventEmitter(this); } start() {} } },
    NetworkObserver: { PageNetwork: { forPageTarget: () => network, Events: {
        Request: 'q', Response: 's', RequestFinished: 'f', RequestFailed: 'x' } } },
    TargetRegistry: { PageTarget },
  };
  const { PageHandler } = load('protocol/PageHandler.js', {
    Components: { classes: {}, interfaces: { nsIWebNavigation: { STOP_NETWORK: 1 } }, utils: {}, results: {} }, dump: () => {},
    ChromeUtils: { importESModule: url => stubs[url.split('/').pop().replace('.js', '')] || new Proxy({}, { get: () => class {} }) },
  }, ['PageHandler']);

  const top = { id: 1, browserId: 9, parent: null };
  const frame = { id: 2, browserId: 9, parent: top, top };
  top.top = top;
  const target = { linkedBrowser: () => ({ browsingContext: top }), browserContext: () => ({}) };
  helper.decorateAsEventEmitter(target);
  const channel = { connect: () => ({ send() {}, emit() {}, dispose() {} }), register: () => () => {} };
  const handler = new PageHandler(target, { emitEvent() {} }, channel);
  handler._frameNavigations.onDocumentRequest('mainframe-9', 'nav-top', 'http://a.test/next');
  handler._frameNavigations.onDocumentRequest('subframe-2', 'nav-frame', 'http://a.test/file');

  const download = Object.assign(new Channel(), { loadInfo: { browsingContext: top, targetBrowsingContext: frame } });
  const interceptor = new DownloadInterceptor({ _browserIdToTarget: new Map([[9, target]]) });
  assert.equal(interceptor.interceptDownloadRequest({}, download, null, {}), false);

  const stopped = [];
  const holding = name => ({ stop: () => stopped.push(name), getAllBrowsingContextsInSubtree: () => [] });
  handler._stopThePagesNavigation('subframe-2', holding('frame'));
  handler._stopThePagesNavigation('mainframe-9', holding('top'));
  assert.deepEqual(stopped, ['top']);
});

test('6 a document that listens to beforeunload keeps its navigation', async () => {
  for (const where of ['top', 'frame']) {
    const { h, top, children, calls } = inFlight();
    if (where === 'top')
      top.currentWindowGlobal.hasBeforeUnload = true;
    else
      children.push({ currentWindowGlobal: { hasBeforeUnload: true } });
    goto(h);
    await flush();
    assert.deepEqual(calls, ['load'], where);
  }
});

test('7 a change of fragment and a load of a frame stop nothing', async () => {
  const sameDocument = inFlight();
  sameDocument.top.currentURI = {};
  goto(sameDocument.h, 'http://a.test/#part');
  await flush();
  assert.deepEqual(sameDocument.calls, ['load']);
  const frame = inFlight();
  frame.top.parent = {};
  goto(frame.h);
  await flush();
  assert.deepEqual(frame.calls, ['load']);
});
