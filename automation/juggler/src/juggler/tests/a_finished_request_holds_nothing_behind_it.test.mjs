// A request that is over holds neither the listener of its channel nor the callbacks behind it, loaded the way the parent
// process loads NetworkObserver.js, with the real Helper, a real NetworkObserver and real NetworkRequests on fake channels.
//
// A NetworkRequest can outlive its end by a long time: it is the notification callbacks of its channel, and a connection keeps
// the callbacks of the request that opened it (an HTTP/2 connection for as long as it lives). The listener and the callbacks it
// replaced are the parent actor of the channel, which holds the browsing context of the page strongly: a closed page stayed
// in memory, with its window, for as long as the connection. Firefox without Juggler lets them go.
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

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005, NS_ERROR_NET_RESET: 0x804b0014 };
// What `instanceof` is asked of: a channel is HTTP when it is one of these.
class HttpChannel { QueryInterface() { return this; } }
class UploadChannel {}
const Ci = {
  nsITransportSecurityInfo: { TLS_VERSION_1: 1, TLS_VERSION_1_1: 2, TLS_VERSION_1_2: 3, TLS_VERSION_1_3: 4 },
  nsIHttpChannel: HttpChannel,
  nsIUploadChannel: UploadChannel,
  nsIContentPolicy: { TYPE_OTHER: 1 },
  nsIChannelEventSink: { REDIRECT_INTERNAL: 4, REDIRECT_STS_UPGRADE: 8 },
};

class EventEmitter {
  on() {}
  off() {}
  once() {}
  emit() {}
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Ci, Cr,
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

const traced = [];
const { NetworkObserver, PageNetwork, BodyFile } = load('NetworkObserver.js', {
  Components: { classes: {}, interfaces: Ci, utils: {}, results: Cr, manager: {},
                Constructor: () => function () {} },
  ChromeUtils: {
    generateQI: () => function () {},
    importESModule: url => /Trace\.js$/.test(url)
      ? { trace: (where, what, detail) => traced.push(JSON.parse(JSON.stringify({ where, what, detail }))) }
      : { Helper, NetUtil: {}, ChannelEventSinkFactory: {}, newProxyInfoFor: () => null },
  },
  Services: {},
  dump: () => {},
}, ['NetworkObserver', 'PageNetwork', 'BodyFile']);

const Events = PageNetwork.Events;

// A page network that keeps what it says, and an observer on it.
function world() {
  traced.length = 0;
  const events = [];
  const pageNetwork = {
    emit: (event, payload) => events.push([event, payload]),
    combinedExtraHTTPHeaders: () => [],
    _interceptedRequests: new Map(),
    _responseStorage: { noteNavigationStart() {}, addResponseBody() {} },
    _requestInterceptionEnabled: false,
    _target: { browserContext: () => ({ requestInterceptionEnabled: false }) },
  };
  PageNetwork.forPageTarget = () => pageNetwork;
  const observer = Object.create(NetworkObserver.prototype);
  observer._channelToRequest = new Map();
  observer._expectedRedirect = new Map();
  observer._targetRegistry = { targetForBrowserId: () => ({}), browserContextForUserContextId: () => undefined };

  // The listener the page gave the first channel, and what it was called with.
  const calls = [];
  const listener = {
    onStartRequest: r => calls.push(['start', r.channelId]),
    onDataAvailable: (r, stream, offset, count) => calls.push(['data', r.channelId, stream, offset, count]),
    onStopRequest: (r, status) => calls.push(['stop', r.channelId, status]),
  };
  return { events, observer, listener, calls };
}

function channel(id, listener, extra = {}) {
  const c = new HttpChannel();
  Object.assign(c, {
    channelId: id,
    isMainDocumentChannel: false,
    URI: { spec: 'https://example.test/' + id },
    requestMethod: 'POST',
    loadInfo: {
      frameBrowsingContext: { browserId: 1, parent: null, id: 1 },
      originAttributes: { userContextId: 0 },
      externalContentPolicyType: 1,
      internalContentPolicyType: 1,
    },
    visitRequestHeaders() {},
    visitResponseHeaders() {},
    responseStatus: 200,
    responseStatusText: 'OK',
    responseEndTime: 1000,
    transferSize: 10,
    encodedBodySize: 10,
    protocolVersion: 'h2',
    notificationCallbacks: null,
    listener,
    setNewListener(l) { const previous = this.listener; this.listener = l; return previous; },
  }, extra);
  return c;
}

// A request as the engine meets it: the channel reaches http-on-modify-request, then its response starts (the start is told).
function started(observer, c) {
  observer._onRequest(c);
  const request = observer._channelToRequest.get(c);
  request.onStartRequest(c);
  return request;
}

const IID = { equals: () => false };

// What the channel had before Juggler: the callbacks that answer for the page (the parent actor of the channel).
const behindOf = page => ({ getInterface: () => page });

function first(observer, listener, page = 'the page', id = 1) {
  const c = channel(id, listener, { notificationCallbacks: behindOf(page) });
  return { c, request: started(observer, c) };
}

// What necko hands the channel a redirect arrives on: the id and the listener of the channel it follows and, unless somebody
// wraps them on the way, its callbacks (HttpBaseChannel::SetupReplacementChannel).
const next = (from, c, callbacks = from) => channel(c.channelId, from, { notificationCallbacks: callbacks });

const holds = request => [request._originalListener, request._previousCallbacks, request._followed].filter(Boolean).length;
const stops = calls => calls.filter(call => call[0] === 'stop').length;

test('before its stop a request answers for the callbacks it replaced; after it holds nothing', () => {
  const { observer, listener, calls } = world();
  const { c, request } = first(observer, listener);
  assert.equal(c.notificationCallbacks.getInterface(IID), 'the page');
  request.onStopRequest(c, 0);
  assert.equal(stops(calls), 1, 'the listener is told the stop first');
  assert.equal(holds(request), 0);
});

test('a request that failed holds nothing after its stop', () => {
  const { observer, listener, calls } = world();
  const { c, request } = first(observer, listener);
  request.onStopRequest(c, Cr.NS_ERROR_NET_RESET);
  assert.equal(stops(calls), 1);
  assert.equal(holds(request), 0);
});

test('a page that goes before the stop: the channel still reaches the chain, which goes with the stop', () => {
  const { observer, listener, calls } = world();
  const { c, request } = first(observer, listener);
  request._endWithItsPage();
  assert.equal(request.getInterface(IID), 'the page', 'a channel still running goes on calling it');
  request.onStartRequest(c);
  request.onStopRequest(c, Cr.NS_BINDING_ABORTED);
  assert.equal(stops(calls), 1);
  assert.equal(holds(request), 0);
});

// Opaque Response Blocking holds the start, the data and the stop of a response until its validator answers, and the channel
// says http-on-stop-request first (OpaqueResponseUtils.cpp). A request ends where its listener is told the stop: nothing the
// engine says before it ends the request, so the body is all there when the client hears of the end.
const ends = events => events.filter(([event]) => event === Events.RequestFinished || event === Events.RequestFailed).length;

test('a response held back: the request ends where the listener is told the stop, once, and then holds nothing', () => {
  const { events, observer, listener, calls } = world();
  const c = channel(1, listener, { notificationCallbacks: behindOf('the page') });
  observer._onRequest(c);
  const request = observer._channelToRequest.get(c);
  observer._onStopRequest?.(c);
  assert.equal(ends(events), 0, 'nothing is over yet');
  assert.equal(request.getInterface(IID), 'the page');
  request.onStartRequest(c);
  request.onDataAvailable(c, 'the stream', 0, 5);
  request.onStopRequest(c, 0);
  assert.deepEqual(calls, [['start', 1], ['data', 1, 'the stream', 0, 5], ['stop', 1, 0]]);
  assert.equal(ends(events), 1);
  assert.equal(holds(request), 0);
});

for (const [name, wrap] of [['the callbacks handed on', request => request],
                            ['the callbacks wrapped on the way (a CORS check)', request => ({ getInterface: iid => request.getInterface(iid) })]]) {
  test(`a redirect, ${name}: the chain answers until the last stop, then no request of it holds anything`, () => {
    const { observer, listener, calls } = world();
    const { c: c1, request: r1 } = first(observer, listener);
    const c2 = next(r1, c1, wrap(r1));
    observer._onRedirect(c1, c2, 0);
    observer._onRequest(c2);
    const r2 = observer._channelToRequest.get(c2);
    r2.onStartRequest(c2);
    assert.equal(c2.notificationCallbacks.getInterface(IID), 'the page');
    r2.onStopRequest(c2, 0);
    assert.equal(stops(calls), 1);
    assert.equal(holds(r2), 0, 'the last request');
    assert.equal(holds(r1), 0, 'the one it followed');
  });
}

test('a redirect held back before the listener is told anything: start, data and stop still reach it', () => {
  const { observer, listener, calls } = world();
  const { c: c1, request: r1 } = first(observer, listener);
  const c2 = next(r1, c1);
  observer._onRedirect(c1, c2, 0);
  observer._onRequest(c2);
  const r2 = observer._channelToRequest.get(c2);
  calls.length = 0; // what the listener hears of the channel the redirect arrives on
  observer._onStopRequest?.(c2);
  r2.onStartRequest(c2);
  r2.onDataAvailable(c2, 'the stream', 0, 5);
  r2.onStopRequest(c2, 0);
  assert.deepEqual(calls.map(call => call[0]), ['start', 'data', 'stop']);
  assert.equal(holds(r2), 0);
  assert.equal(holds(r1), 0);
});

test('the stop of the channel a redirect left, said before the new one starts, does not take the chain from the new one', () => {
  const { observer, listener, calls } = world();
  const { c: c1, request: r1 } = first(observer, listener);
  const c2 = next(r1, c1);
  observer._onRedirect(c1, c2, 0);
  observer._onStopRequest?.(c1);
  assert.equal(r1.getInterface(IID), 'the page');
  r1.onStartRequest(c2);
  r1.onStopRequest(c2, 0);
  assert.equal(stops(calls), 1, 'the listener is still told');
  assert.equal(holds(r1), 0);
});

test('a 407 answered on the same channel: nothing is held after the stop', () => {
  const { observer, listener } = world();
  const { c, request: r1 } = first(observer, listener);
  observer._onRedirect(c, c, 0);
  observer._onRequest(c);
  const r2 = observer._channelToRequest.get(c);
  assert.notEqual(r2, r1);
  assert.equal(c.notificationCallbacks.getInterface(IID), 'the page');
  r2.onStopRequest(c, 0);
  assert.equal(holds(r2), 0);
  assert.equal(holds(r1), 0);
});

test('an internal redirect: the stop of the replaced channel keeps the chain, the stop of the new one drops it', () => {
  const { observer, listener } = world();
  const { c: c1, request } = first(observer, listener);
  const c2 = next(request, channel(2, undefined));
  observer._onRedirect(c1, c2, Ci.nsIChannelEventSink.REDIRECT_INTERNAL);
  observer._onRequest(c2);
  request.onStopRequest(c1, Cr.NS_BINDING_ABORTED);
  assert.equal(request.getInterface(IID), 'the page');
  request.onStopRequest(c2, 0);
  assert.equal(holds(request), 0);
});

test('a redirect to a channel that is not HTTP: its stop reaches the listener, then nothing is held', () => {
  const { observer, listener, calls } = world();
  const { c, request } = first(observer, listener);
  const data = { channelId: 'data:' };
  observer._onRedirect(c, data, 0);
  request.onStartRequest(data);
  assert.equal(request.getInterface(IID), 'the page');
  request.onStopRequest(data, 0);
  assert.equal(stops(calls), 1);
  assert.equal(holds(request), 0);
});

test('a redirect whose new channel dies before it is adopted: nothing is held after its stop', () => {
  const { observer, listener } = world();
  const { c: c1, request } = first(observer, listener);
  const c2 = next(request, c1);
  c2.status = Cr.NS_BINDING_ABORTED;
  observer._onRedirect(c1, c2, 0);
  observer._onStopRequest?.(c2);
  request.onStopRequest(c2, c2.status);
  assert.equal(holds(request), 0);
});

test('two pages loading together: the stop of one leaves the chain of the other whole', () => {
  const { observer, listener, calls } = world();
  const one = first(observer, listener, 'the first page', 1);
  const two = first(observer, listener, 'the second page', 2);
  one.request.onStopRequest(one.c, 0);
  assert.equal(holds(one.request), 0);
  assert.equal(two.request.getInterface(IID), 'the second page');
  two.request.onStopRequest(two.c, 0);
  assert.equal(stops(calls), 2);
  assert.equal(holds(two.request), 0);
});

test('a body copied to a file: once finished it holds neither the tee nor the listener behind it', () => {
  const file = Object.create(BodyFile.prototype);
  file._copy = { finish: () => Promise.resolve(true) };
  file._finished = null;
  file.listener = { tee: true };
  file.finish();
  assert.equal(file.listener, null);
});
