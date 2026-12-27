// The connection to the DoH server of a context (nsIJugglerExitReflex.warmTheDoHOfAContext) is not opened for a context that is offline.
// Offline (BrowserContext.forceOffline, the state Browser.setOnlineOverride writes through setForceOffline) the context has no network: a
// connection to its DoH server would be one a user never opens. The decision is Juggler's, taken in the two places that warm: the proxy
// of a context (BrowserContext.setProxy) and the first page of a context that has none of its own (warmTheDoHOfTheFirstPage).
//
// The real TargetRegistry and BrowserContext run here on stubs, with a service of the engine that counts the warms.
//
// Red on the old code: the context that is offline was warmed as one that is online.
//
// Run: node --test juggler/tests/a_context_that_is_offline_opens_no_connection_to_the_doh_server.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(ROOT, rel), 'utf8');

function load(file, scope, names) {
  const source = read(file).replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005 };
const Ci = { nsIProtocolProxyChannelFilter: {}, nsIJugglerExitReflex: { name: 'nsIJugglerExitReflex' } };
const CONTRACT = '@mozilla.org/juggler/exit-reflex;1';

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

const proxy = host => ({
  type: 'socks', host, port: 1080, bypass: [],
  road: { forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' }, exit: { v4: true, v6: null, udp: 'whole' } },
});

// The engine's service: every warm is recorded by the context it was asked for.
function session() {
  const warmed = [];
  const confirmed = [];
  const service = {
    declareLaunchUdpRoad() { return Promise.resolve(true); },
    declareContextUdpRoad() { return Promise.resolve(true); },
    warmTheDoHOfAContext(userContextId) { warmed.push(userContextId); },
    // The confirmation of the DoH of a road (confirmTheDoHOfAContext) is asked as warmTheDoHOfAContext is: every one is recorded.
    confirmTheDoHOfAContext(userContextId) { confirmed.push(userContextId); return Promise.resolve(true); },
  };
  const Cc = { [CONTRACT]: { getService: iface => { assert.equal(iface, Ci.nsIJugglerExitReflex); return service; } } };
  const modules = {
    Helper,
    deriveRoad() {},
    GoneContexts: load('GoneContexts.js', {}, ['GoneContexts']).GoneContexts,
    ContextualIdentityService: { create: () => ({ userContextId: 11 }), remove() {}, getPublicIdentities: () => [] },
    newProxyInfoFor: p => ({ proxyInfoOf: p.host }),
    proxyForHost: (record, host) => !record || record.bypass.some(s => host.endsWith(s)) ? null : record,
  };
  const { TargetRegistry, BrowserContext, warmTheDoHOfTheFirstPage } = load('TargetRegistry.js', {
    Ci, Cc, Components: { results: Cr, utils: { reportError: e => { throw e; } } },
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
  }, ['TargetRegistry', 'BrowserContext', 'warmTheDoHOfTheFirstPage']);
  const registry = Object.create(TargetRegistry.prototype);
  registry._browserProxy = null;
  registry._browserProxyDecided = false;
  registry._browserProxyListeners = [];
  registry._proxiesWithClashingAuthCacheKeys = new Set();
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  const context = new BrowserContext(registry, 'context-1', false);
  return { registry, context, warmed, confirmed, warmTheDoHOfTheFirstPage };
}

test('the proxy of a context that is online opens its connection to the DoH server, one that is offline does not', async () => {
  for (const [offline, expected] of [[false, 1], [true, 0]]) {
    const { context, warmed, confirmed } = session();
    context.setForceOffline(offline);
    await context.setProxy(proxy('ctx.example'));
    assert.equal(context.forceOffline, offline);
    assert.equal(warmed.length, expected, `forceOffline ${offline}`);
    // The confirmation of its DoH is a connection to the DoH server too: a context that is offline does not ask it either.
    assert.equal(confirmed.length, expected, `forceOffline ${offline}: the confirmation of the DoH`);
    if (expected) {
      assert.deepEqual(warmed, [context.userContextId]);
      assert.deepEqual(confirmed, [context.userContextId]);
    }
  }
});

test('the first page of a context that takes the proxy of the launch is warmed when the context is online, not when it is offline', () => {
  for (const [offline, expected] of [[false, 1], [true, 0]]) {
    const { registry, context, warmed, warmTheDoHOfTheFirstPage } = session();
    registry._browserProxy = proxy('launch.example');
    context.setForceOffline(offline);
    warmTheDoHOfTheFirstPage(registry, context, true);
    assert.equal(warmed.length, expected, `forceOffline ${offline}`);
  }
});
