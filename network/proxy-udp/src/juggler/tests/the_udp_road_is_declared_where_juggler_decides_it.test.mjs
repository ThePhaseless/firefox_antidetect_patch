// The road of the UDP of a PeerConnection is declared where Juggler decides the proxy of a road (netwerk/socket/StealthPcUdpRoad.h).
//
// A PeerConnection that starts its ICE gather while its lookup of the proxy has not answered cannot say which exit it leaves by, and the
// guard of the host addresses leaves the IPv6 host address out. The type of the road is known in the parent when Juggler decides it: the
// launch (Browser.setBrowserProxy, Browser.setNoBrowserProxy) and a context with a proxy of its own (Browser.setContextProxy). Juggler
// hands the service of the engine (nsIJugglerExitReflex) the nsIProxyInfo the lookup of that PeerConnection would have been given, and the
// command answers after the service has delivered it. What is asserted here is the answer (the same nsIProxyInfo object the filter gives
// a channel for https://stun.invalid/ of that context), the cases where no record applies, and the wait; the kind computed from it and
// its delivery to the process that makes the sockets are the gtests of dom/media/webrtc/transport/test/gtest/TestStealthPcUdpRoadDeclared.cpp.
//
// The real TargetRegistry, BrowserContext and SessionRoute run here on stubs of the engine.
//
// Red on the old code: no service method was asked, so every case that expects a declaration finds none (the first assert of each) and the
// commands answered without waiting for one (the `settled` asserts of the test that holds the promise open).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { giveTheEngine } from './_exit_reflex.mjs';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(ROOT, rel), 'utf8');

function load(file, scope, names) {
  const source = read(file).replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005 };
const Ci = { nsIProtocolProxyChannelFilter: {}, nsIJugglerExitReflex: { name: 'nsIJugglerExitReflex' }, nsIProxyInfo: { CARRIES_COHERENT_UDP: 4 } };
const CONTRACT = '@mozilla.org/juggler/exit-reflex;1';
const UDP_LOOKUP_URI_HOST = 'stun.invalid';

class EventEmitter {
  on() {}
  off() {}
  once() {}
  emit() {}
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Services: { obs: { addObserver() {}, removeObserver() {} } },
  Ci, Cr,
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

const tick = () => new Promise(resolve => setImmediate(resolve));

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return { promise, resolve, reject };
}

async function settled(promise) {
  let done = false;
  promise.then(() => { done = true; }, () => { done = true; });
  await tick();
  return done;
}

// The road of a command, as the three carry it: the forms all accepted; `v6` and `udp` ('coherent' is `whole`) are the families and the UDP
// of the exit, as the tests of this file say them.
const roadOf = ({ v6, udp } = {}) => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: v6 === undefined ? null : v6, udp: udp === 'coherent' ? 'whole' : 'none' },
});
const socks = (host, extra = {}) => {
  const { v6, udp, ...rest } = { udp: 'coherent', ...extra };
  return { type: 'socks', host, port: 1080, bypass: [], road: roadOf({ v6, udp }), username: 'u', password: 'p', ...rest };
};
const http = (host, extra = {}) => {
  const { v6, udp, ...rest } = extra;
  return { type: 'http', host, port: 3128, bypass: [], road: roadOf({ v6, udp }), ...rest };
};

// The service of the engine: records what it is asked to declare, and delivers what `delivery()` gives (a promise a test settles).
function fakeService(delivery = () => Promise.resolve(true)) {
  const declared = [];
  const service = {
    declareLaunchUdpRoad(info) { declared.push(['launch', info]); return delivery(); },
    declareContextUdpRoad(userContextId, hasOwn, info) { declared.push(['context', userContextId, hasOwn, info]); return delivery(); },
    // The connection to the DoH server of a context (nsIJugglerExitReflex.warmTheDoHOfAContext): not what this file is about, nothing to do.
    warmTheDoHOfAContext() {},
    // The confirmation of the DoH of a road: not what this file is about, confirmed at once.
    confirmTheDoHOfAContext() { return Promise.resolve(true); },
  };
  return { declared, Cc: { [CONTRACT]: { getService: iface => { assert.equal(iface, Ci.nsIJugglerExitReflex); return service; } } } };
}

// A registry with the real filter functions of SessionRoute.js: the nsIProxyInfo of a record is the object `newProxyInfoFor` caches, as the
// filter hands it to a channel.
function session(Cc) {
  const reported = [];
  const routeScope = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => {
          if (args[0] === 'refused')
            throw new Error('NS_ERROR_NOT_IMPLEMENTED');
          return { args };
        },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => ({ init() {}, update() {}, finish: () => '' }) },
    },
    Ci: { nsIProxyInfo: Ci.nsIProxyInfo, nsICryptoHash: { SHA256: 3 }, nsIInterfaceRequestor: {}, nsIAuthPrompt2: {}, nsICancelable: {} },
    ChromeUtils: { generateQI: () => ({}) },
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it when it builds a proxy info).
  giveTheEngine(routeScope);
  const route = load('SessionRoute.js', routeScope, ['newProxyInfoFor', 'proxyForHost']);
  let nextUserContextId = 20;
  const modules = {
    Helper,
    deriveRoad() {},
    GoneContexts: load('GoneContexts.js', {}, ['GoneContexts']).GoneContexts,
    ContextualIdentityService: { create: () => ({ userContextId: nextUserContextId++ }), remove() {}, getPublicIdentities: () => [] },
    newProxyInfoFor: route.newProxyInfoFor,
    proxyForHost: route.proxyForHost,
  };
  const { TargetRegistry, BrowserContext } = load('TargetRegistry.js', {
    Ci, Cc, Components: { results: Cr, utils: { reportError: e => reported.push(e) } },
    ChromeUtils: { importESModule: () => modules, getAllDOMProcesses: () => [] },
    Services: {
      prefs: {},
      obs: { notifyObservers() {} },
      ppmm: { sharedData: { has: () => false, set() {}, delete() {}, flush() {} } },
    },
    NetUtil: {},
    dump: () => {},
    setTimeout,
    Date,
  }, ['TargetRegistry', 'BrowserContext']);
  const registry = Object.create(TargetRegistry.prototype);
  registry._browserProxy = null;
  registry._browserProxyDecided = false;
  registry._browserProxyListeners = [];
  registry._proxiesWithClashingAuthCacheKeys = new Set();
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  const newContext = id => new BrowserContext(registry, id, false);
  // What the filter of Juggler gives a channel of the lookup of a PeerConnection of a context: https://stun.invalid/ and the load info of its
  // document. `registry.getProxyInfo` is the record the filter answers with (NetworkObserver._answerProxyFilter), and `newProxyInfoFor` the
  // nsIProxyInfo it builds from it.
  const filterAnswer = userContextId => {
    const record = registry.getProxyInfo({ URI: { host: UDP_LOOKUP_URI_HOST }, loadInfo: { originAttributes: { userContextId } } });
    return record ? route.newProxyInfoFor(record) : null;
  };
  return { registry, newContext, filterAnswer, reported, infoOf: route.newProxyInfoFor };
}

test('the road of the launch is declared with the nsIProxyInfo the filter gives a channel of the lookup: a proxy, or none', async () => {
  for (const [label, decide, expectProxy] of [
    ['no proxy', registry => registry.setNoBrowserProxy(roadOf()), false],
    ['a SOCKS5 proxy', registry => registry.setBrowserProxy(socks('gw.example')), true],
    ['an HTTP proxy', registry => registry.setBrowserProxy(http('gw.example')), true],
    ['a proxy whose bypass list covers another name', registry => registry.setBrowserProxy(socks('gw.example', { bypass: ['.corp.example'] })), true],
  ]) {
    const { declared, Cc } = fakeService();
    const { registry, filterAnswer } = session(Cc);
    await decide(registry);
    assert.equal(declared.length, 1, `${label}: one declaration for the launch`);
    const [kind, info] = declared[0];
    assert.equal(kind, 'launch', label);
    assert.equal(info, filterAnswer(0), `${label}: the very object the filter gives a channel of https://stun.invalid/`);
    assert.equal(info !== null, expectProxy, label);
  }
});

test('a bypass list that covers the lookup\'s name declares no proxy: it is judged on stun.invalid, not on the page', async () => {
  const { declared, Cc } = fakeService();
  const { registry, filterAnswer } = session(Cc);
  await registry.setBrowserProxy(socks('gw.example', { bypass: ['.invalid'] }));
  assert.deepEqual(declared, [['launch', null]], 'the filter answers the default road for that name: no record, so none is declared');
  assert.equal(filterAnswer(0), null);
});

test('a road that no record applies to is declared with no proxy info, and what that means is the engine\'s to say', async () => {
  // The proxy type of the session is read where the kind is made (netwerk/socket/StealthPcUdpRoad.cpp, StealthPcUdpRoadDeclare), not here:
  // no source of Juggler names it. The default of the type is held by netwerk/test/unit/test_stealth_system_proxy_is_off.js.
  const { declared, Cc } = fakeService();
  const { registry, newContext } = session(Cc);
  await registry.setNoBrowserProxy(roadOf());
  const context = newContext('context-1');
  await context.setProxy(socks('ctx.example', { bypass: ['.invalid'] }));
  assert.deepEqual(declared, [['launch', null], ['context', context.userContextId, true, null]]);
  assert.doesNotMatch(read('TargetRegistry.js'), /network\.proxy\.type/);
});

test('a context with a proxy of its own declares it, with the nsIProxyInfo the filter gives its own channel', async () => {
  for (const [label, record, expectProxy] of [
    ['a SOCKS5 proxy', socks('ctx.example'), true],
    ['an HTTP proxy', http('ctx.example'), true],
    ['a bypass list that covers another name', socks('ctx.example', { bypass: ['.corp.example'] }), true],
    ['a bypass list that covers the lookup\'s name', socks('ctx.example', { bypass: ['.invalid'] }), false],
  ]) {
    const { declared, Cc } = fakeService();
    const { registry, newContext, filterAnswer } = session(Cc);
    await registry.setBrowserProxy(socks('launch.example'));
    declared.length = 0;
    const context = newContext('context-1');
    await context.setProxy(record);
    assert.equal(declared.length, 1, `${label}: one declaration`);
    const [kind, userContextId, hasOwn, info] = declared[0];
    assert.equal(kind, 'context', label);
    assert.equal(userContextId, context.userContextId, `${label}: the context's own id`);
    assert.equal(hasOwn, true, label);
    assert.equal(info, filterAnswer(context.userContextId), `${label}: the very object the filter gives its channel`);
    assert.equal(info !== null, expectProxy, label);
    assert.notEqual(info, filterAnswer(0), `${label}: not the road of the launch`);
  }
});

test('a context is declared with no `v6` as well as with it: the road does not depend on IPv6', async () => {
  for (const extra of [{}, { v6: '2001:db8::1' }, { v6: null }]) {
    const { declared, Cc } = fakeService();
    const { newContext } = session(Cc);
    await newContext('context-1').setProxy(socks('ctx.example', extra));
    assert.equal(declared.length, 1, JSON.stringify(extra));
  }
  const { declared, Cc } = fakeService();
  const { registry } = session(Cc);
  await registry.setBrowserProxy(socks('gw.example'));
  assert.equal(declared.length, 1, 'the launch knows nothing of IPv6 here: its fact is the engine\'s');
});

test('the commands answer only after the service delivered the declaration, for the launch and for a context', async () => {
  for (const [label, command] of [
    ['Browser.setBrowserProxy', ({ registry }) => registry.setBrowserProxy(socks('gw.example'))],
    ['Browser.setNoBrowserProxy', ({ registry }) => registry.setNoBrowserProxy(roadOf())],
    ['Browser.setContextProxy', ({ newContext }) => newContext('context-1').setProxy(socks('ctx.example'))],
    ['Browser.setContextProxy, with IPv6', ({ newContext }) => newContext('context-1').setProxy(socks('ctx.example', { v6: '2001:db8::1' }))],
  ]) {
    const delivery = deferred();
    const { declared, Cc } = fakeService(() => delivery.promise);
    const answer = command(session(Cc));
    assert.equal(declared.length, 1, `${label}: the declaration is made in the turn of the command`);
    assert.equal(await settled(answer), false, `${label}: answered before the process that makes the sockets had the road`);
    delivery.resolve(true);
    assert.equal(await answer, undefined, `${label}: the protocol result is empty`);
    assert.equal(await settled(answer), true, label);
  }
});

test('the command waits for both the declaration and the confirmation of the DoH, whichever comes last', async () => {
  const confirmation = deferred();
  const delivery = deferred();
  const { Cc } = fakeService(() => delivery.promise);
  const service = Cc[CONTRACT].getService(Ci.nsIJugglerExitReflex);
  service.confirmTheDoHOfAContext = () => confirmation.promise;
  const answer = session(Cc).newContext('context-1').setProxy(socks('ctx.example', { v6: '2001:db8::1' }));
  delivery.resolve(true);
  assert.equal(await settled(answer), false, 'the declaration is delivered, the confirmation is not');
  confirmation.resolve(true);
  assert.equal(await settled(answer), true);
});

test('the three handlers return the promise of the registry, with no await of their own', () => {
  const handler = read('protocol/BrowserHandler.js');
  const body = name => {
    const start = handler.indexOf(`['Browser.${name}']`);
    return handler.slice(start, handler.indexOf('\n  }\n', start));
  };
  assert.match(body('setBrowserProxy'), /return this\._targetRegistry\.setBrowserProxy\(\{/);
  assert.match(body('setNoBrowserProxy'), /return this\._targetRegistry\.setNoBrowserProxy\(road\);/);
  assert.match(body('setContextProxy'), /return browserContext\.setProxy\(\{/);
  for (const name of ['setBrowserProxy', 'setNoBrowserProxy', 'setContextProxy'])
    assert.doesNotMatch(body(name), /\bawait\b/, name);
});

test('a declaration that fails or is refused is no failure of the command: it is reported and the command answers', async () => {
  for (const delivery of [() => Promise.reject(new Error('the message was lost')), () => { throw new Error('the service threw'); }]) {
    const { Cc } = fakeService(delivery);
    const { registry, newContext, reported } = session(Cc);
    await registry.setBrowserProxy(socks('gw.example'));
    await registry.setNoBrowserProxy(roadOf());
    await newContext('context-1').setProxy(socks('ctx.example'));
    assert.equal(registry._browserProxy, null, 'the road stays decided');
    assert.equal(reported.length, 3, 'each failure is reported, not swallowed');
  }
});

test('a build with no such service declares nothing, and the commands answer at once', async () => {
  for (const Cc of [{}, { [CONTRACT]: undefined }, { [CONTRACT]: { getService() { throw new Error('NS_ERROR_NO_INTERFACE'); } } }]) {
    const { registry, newContext, reported } = session(Cc);
    const context = newContext('context-1');
    for (const answer of [registry.setBrowserProxy(socks('gw.example')), registry.setNoBrowserProxy(roadOf()), context.setProxy(socks('ctx.example'))])
      assert.equal(await settled(answer), true);
    assert.equal(reported.length, 0);
  }
});

test('a refusal and a rollback declare nothing: the road was not decided', async () => {
  const { declared, Cc } = fakeService();
  const refusing = session(Cc);
  assert.throws(() => refusing.registry.setBrowserProxy({ type: 'refused', host: 'gw.example', port: 1, bypass: [] }), /NS_ERROR_NOT_IMPLEMENTED/);
  assert.deepEqual(declared, [], 'a proxy that cannot be expressed is refused before anything is declared');
});
