// The 407 of the proxy of a request that has no page is answered with the credentials of the proxy, and a window is offered to it
// only where the callbacks Juggler replaced (or the load group) would have offered one.
//
// Juggler puts its NetworkRequest as the notification callbacks of every HTTP channel and answers nsIAuthPrompt2 itself. For a
// channel with no page (the captive portal check of the browser, any request of the browser itself) it answered `false` (a person
// who closed the window of the proxy: nsHttpChannel.cpp ends the channel), so the detector retried up to
// captivedetect.maxRetryCount times, each retry a GET without credentials to the proxy; the retail sends one per channel.
// The credentials of the proxy are the record's the request leaves by, page or not (TargetRegistry.getProxyInfo), and a channel
// whose callbacks and load group offer no window gets NS_ERROR_NO_INTERFACE from Juggler, so its 407 stays the answer as in the
// retail (nsHttpChannelAuthProvider::PromptForIdentity).
//
// This test runs the REAL text of NetworkObserver.js (NetworkRequest.promptAuth, getInterface) and of SessionRoute.js
// (answerProxyChallenge, proxyAuthCallbacks), on stubs of the platform only.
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

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005, NS_ERROR_NO_INTERFACE: 0x80004002 };
// The constants of nsIAuthInformation, as the platform stub of this test gives them (netwerk/base/nsIAuthInformation.idl: AUTH_HOST = 1 at
// line 24, AUTH_PROXY = 2 at line 29, PREVIOUS_FAILED = 16 at line 56). The test runs on a tree that holds only the Juggler folder, so it
// does not read the IDL.
const nsIAuthInformation = { AUTH_HOST: 1, AUTH_PROXY: 2, PREVIOUS_FAILED: 16 };
const iid = name => ({ name, equals(other) { return other === this; } });
const Ci = {
  nsIAuthInformation,
  nsIAuthPrompt: iid('nsIAuthPrompt'),
  nsIAuthPrompt2: iid('nsIAuthPrompt2'),
  nsIAuthPromptProvider: iid('nsIAuthPromptProvider'),
  nsINetworkInterceptController: iid('nsINetworkInterceptController'),
  nsIInterfaceRequestor: iid('nsIInterfaceRequestor'),
  nsITransportSecurityInfo: { TLS_VERSION_1: 1, TLS_VERSION_1_1: 2, TLS_VERSION_1_2: 3, TLS_VERSION_1_3: 4 },
};

class EventEmitter { on() {} off() {} once() {} emit() {} }

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Ci, Cr,
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

const { answerProxyChallenge, proxyAuthCallbacks } = load('SessionRoute.js', {
  Ci, Cr, Math, Set, WeakMap, Components: { Exception: class extends Error {} },
  ChromeUtils: { generateQI: () => () => {} },
}, ['answerProxyChallenge: (typeof answerProxyChallenge === "function" ? answerProxyChallenge : undefined)', 'proxyAuthCallbacks']);

const { NetworkRequest } = load('NetworkObserver.js', {
  Components: { classes: {}, interfaces: Ci, utils: {}, results: Cr, manager: {}, Constructor: () => function () {} },
  ChromeUtils: { importESModule: () => ({ Helper, NetUtil: {}, ChannelEventSinkFactory: {}, newProxyInfoFor: () => null, answerProxyChallenge }) },
  Services: {},
  dump: () => {},
}, ['NetworkRequest']);

// A request built the way the other tests of this folder build one (the constructor needs a whole channel): the fields the answer reads.
function request({ page, record, previous, loadGroupCallbacks, httpCredentials }) {
  const expected = [];
  const r = Object.create(NetworkRequest.prototype);
  r._pageNetwork = page ? { _target: { browserContext: () => ({ httpCredentials }) } } : undefined;
  r._previousCallbacks = previous;
  r.httpChannel = { channelId: 41, loadGroup: loadGroupCallbacks ? { notificationCallbacks: loadGroupCallbacks } : null };
  r._networkObserver = {
    _targetRegistry: { getProxyInfo: () => record },
    _expectRedirect: (id, from) => expected.push([id, from]),
  };
  return { r, expected };
}

const channel = { URI: { scheme: 'http', hostPort: 'detectportal.example:80' } };
const info = flags => ({ flags, username: '', password: '' });
const THE_PROXY = { username: 'user-proxy', password: 'secret-of-the-proxy' };
// The callbacks of an XHR with a window to ask a person: they offer the prompt of the window watcher.
const offersAWindow = { getInterface: i => { if (i === Ci.nsIAuthPrompt2) return {}; throw Cr.NS_ERROR_NO_INTERFACE; } };
const offersNothing = { getInterface: () => { throw Cr.NS_ERROR_NO_INTERFACE; } };

test('the challenge of the proxy is answered with the credentials of the record when the request has no page', () => {
  const { r, expected } = request({ page: false, record: THE_PROXY });
  const authInfo = info(nsIAuthInformation.AUTH_PROXY);
  assert.equal(r.promptAuth(channel, 0, authInfo), true);
  assert.equal(authInfo.username, THE_PROXY.username);
  assert.equal(authInfo.password, THE_PROXY.password);
  // The retry with the header is the same request: it arrives as a redirect of this one.
  assert.deepEqual(expected, [['41', r]]);
});

test('the challenge of the proxy is answered the same way with a page', () => {
  const { r } = request({ page: true, record: THE_PROXY });
  const authInfo = info(nsIAuthInformation.AUTH_PROXY);
  assert.equal(r.promptAuth(channel, 0, authInfo), true);
  assert.equal(authInfo.username, THE_PROXY.username);
});

test('a challenge that failed once, or a request that goes direct, or a proxy without credentials, is not answered', () => {
  const failed = request({ page: false, record: THE_PROXY });
  assert.equal(failed.r.promptAuth(channel, 0, info(nsIAuthInformation.AUTH_PROXY | nsIAuthInformation.PREVIOUS_FAILED)), false);
  const direct = request({ page: false, record: null });
  assert.equal(direct.r.promptAuth(channel, 0, info(nsIAuthInformation.AUTH_PROXY)), false);
  const noCredentials = request({ page: false, record: { username: '', password: '' } });
  assert.equal(noCredentials.r.promptAuth(channel, 0, info(nsIAuthInformation.AUTH_PROXY)), false);
  assert.deepEqual([failed.expected, direct.expected, noCredentials.expected], [[], [], []]);
});

test('the challenge of a site still needs a page, and the credentials of its context', () => {
  const noPage = request({ page: false, record: THE_PROXY, httpCredentials: { username: 'u', password: 'p' } });
  assert.equal(noPage.r.promptAuth(channel, 0, info(nsIAuthInformation.AUTH_HOST)), false);
  const withPage = request({ page: true, record: THE_PROXY, httpCredentials: { username: 'u', password: 'p' } });
  const authInfo = info(nsIAuthInformation.AUTH_HOST);
  assert.equal(withPage.r.promptAuth(channel, 0, authInfo), true);
  assert.equal(authInfo.username, 'u');
});

test('the pingsender and the browser answer a proxy challenge by the same rule', () => {
  const callbacks = proxyAuthCallbacks(THE_PROXY);
  const a = info(nsIAuthInformation.AUTH_PROXY);
  const b = info(nsIAuthInformation.AUTH_PROXY);
  assert.equal(callbacks.promptAuth(channel, 0, a), request({ page: false, record: THE_PROXY }).r.promptAuth(channel, 0, b));
  assert.deepEqual([a.username, a.password], [b.username, b.password]);
});

test('a channel with no page is offered the window only where the callbacks it replaced, or its load group, would offer one', () => {
  for (const iidName of ['nsIAuthPrompt2', 'nsIAuthPromptProvider']) {
    const asked = Ci[iidName];
    // Callbacks that offer a window (the XHR of the captive portal check): Juggler offers its own, and answers the proxy.
    assert.equal(request({ page: false, record: THE_PROXY, previous: offersAWindow }).r.getInterface(asked) !== undefined, true, `${iidName}: the callbacks offer a window`);
    // The load group offers one.
    assert.ok(request({ page: false, record: THE_PROXY, previous: offersNothing, loadGroupCallbacks: offersAWindow }).r.getInterface(asked), `${iidName}: the load group offers a window`);
    // Nobody offers one: no interface, the 407 is the answer.
    for (const none of [undefined, offersNothing]) {
      assert.throws(() => request({ page: false, record: THE_PROXY, previous: none, loadGroupCallbacks: none }).r.getInterface(asked),
        e => e === Cr.NS_ERROR_NO_INTERFACE, `${iidName}: no window is offered`);
    }
    // A channel with a page is answered by Juggler as it always was.
    assert.ok(request({ page: true, record: THE_PROXY, previous: offersNothing }).r.getInterface(asked), `${iidName}: a page`);
  }
});
