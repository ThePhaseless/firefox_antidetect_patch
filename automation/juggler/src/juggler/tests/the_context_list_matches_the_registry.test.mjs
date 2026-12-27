// The roads (network.trr.stealth.roads) are the registry's own answer, published: one entry for the browser and one for each context
// with a proxy of its own, an entry with a proxy type for a road that has a proxy.
//
// The engine's resolver hook chooses per lookup by the user context of the
// lookup: a context the roads cover with a proxy resolves over DoH through its proxy, any
// other resolves natively. The roads must therefore say, after EVERY event that
// changes a proxy, exactly what the channel filter would say: for a context id,
// proxyFor(id) is a proxy iff the key `*` or the id has an entry with a proxy type. A lookup that finds
// "no proxy" for a context whose proxy is active leaks the name to the host's
// resolver.
//
// In the same entries the families of the exit (read by StealthExitFamily.cpp): the contexts with a proxy of their own whose entry
// lacks the token `v6` are those whose record does not carry an address in `road.exit.v6`, and those whose entry lacks `v4` are those whose
// record says `road.exit.v4: false` (lackingOf).
//
// The real TargetRegistry, BrowserContext, SessionRoute.deriveRoad and TrrPrefs run here on stubs.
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

// A name the file does not define is undefined, so a test that needs it fails on its own assertion, not on a ReferenceError.
function load(file, scope, names) {
  const source = read(file).replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.map(n => `${n}: typeof ${n} === 'undefined' ? undefined : ${n}`).join(', ')} };`, scope);
  return scope.__names;
}

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005 };
const Ci = { nsIProtocolProxyChannelFilter: {} };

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

const ROADS = 'network.trr.stealth.roads';
const FORMS = 'name,address';

// The entry of a road in the roads pref: the type of the proxy, the forms (all accepted here), `v4` unless the exit has none, `v6` only
// when the exit has IPv6.
const V6 = '2001:db8::1';
const entry = (key, { type = 'socks5', v4 = true, v6 = false } = {}) =>
  `${key}=${[type, FORMS, v4 ? 'v4' : null, v6 ? `v6:${V6}` : null].filter(Boolean).join(',')}`;
// The entry of the direct line (Browser.setNoBrowserProxy with the road of the home line of these tests): no type.
const DIRECT = '*=name,address,v4';

// What the roads pref says, read back as the lists the engine used to publish: the keys that have a proxy (`*` first, then the ids
// ascending), and the ids of the contexts of their own whose entry lacks `v6`, or `v4`. The entries without a type are the direct line.
const TYPES = ['http', 'socks4', 'socks5'];
const parsed = roads => (roads || '').split(';').filter(Boolean).map(e => {
  const [key, tokens] = e.split('=');
  return [key, tokens.split(',')];
});
const proxied = roads => parsed(roads).filter(([, tokens]) => tokens.some(t => TYPES.includes(t))).map(([key]) => key).join(',');
const lacking = (roads, token) => parsed(roads)
    .filter(([key, tokens]) => key !== '*' && tokens.some(t => TYPES.includes(t)) && !tokens.some(t => t === token || t.startsWith(`${token}:`))).map(([key]) => key).join(',');
const proxiedOf = prefs => proxied(prefs.user.get(ROADS));
const lackingOf = (prefs, token) => lacking(prefs.user.get(ROADS), token);
const NAMES = 'network.trr.excluded-domains';

// `fail.on(kind, name)` makes a write ('set') or a clear ('clear') throw.
function fakePrefs() {
  const user = new Map();
  const log = [];
  const fail = { on: null };
  const need = name => {
    if (!user.has(name))
      throw new Error('NS_ERROR_UNEXPECTED ' + name);
    return user.get(name);
  };
  const set = (name, v) => {
    if (fail.on && fail.on('set', name))
      throw new Error('NS_ERROR_FAILURE ' + name);
    log.push(['set', name, v]);
    user.set(name, v);
  };
  return {
    user, log, fail,
    prefHasUserValue: name => user.has(name),
    getIntPref: need, getBoolPref: need,
    getStringPref: (name, fallback) => user.has(name) || fallback === undefined ? need(name) : fallback,
    setIntPref: set, setStringPref: set, setBoolPref: set,
    clearUserPref: name => {
      if (fail.on && fail.on('clear', name))
        throw new Error('NS_ERROR_FAILURE ' + name);
      log.push(['clear', name]);
      user.delete(name);
    },
  };
}

const trrModule = prefs => load('TrrPrefs.js', { Services: { prefs }, URL },
    ['syncTrrPrefs', 'roadEntry', 'roadsFor', 'trrStateFor']);

// The user values, in a fixed order (a rolled back pref is re-inserted last).
const values = map => [...map].sort(([a], [b]) => a < b ? -1 : 1);

// The road of a command, as the commands carry it: the forms all accepted; the exit has IPv4 unless `v4` is false, and IPv6 (with its
// address) only when `v6` is true (an absent `v6` is no IPv6: null).
const roadOf = ({ v4, v6 } = {}) => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: v4 !== false, v6: v6 === true ? V6 : null, udp: 'none' },
});
const proxy = (host, extra = {}) => {
  const { v4, v6, ...rest } = extra;
  return { type: 'socks', host, port: 1080, bypass: [], road: roadOf({ v4, v6 }), ...rest };
};
// The proxy of the launch: the family of the exit of the launch is the declared network, and the entry of the browser says IPv6.
const launch = (host, extra = {}) => proxy(host, { v6: true, ...extra });

function session() {
  const prefs = fakePrefs();
  prefs.user.set('network.trr.uri', 'https://mozilla.cloudflare-dns.com/dns-query');
  const { syncTrrPrefs, roadEntry } = trrModule(prefs);
  // The real deriveRoad: the proxy info of a proxy is refused by the proxy service for the type 'refused', and the prefs follow.
  const routeScope = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => {
          if (args[0] === 'refused')
            throw new Error('NS_ERROR_NOT_IMPLEMENTED');
          return {};
        },
      }) },
    },
    Ci: { nsIProxyInfo: {}, nsICryptoHash: { SHA256: 3 } },
    ChromeUtils: { importESModule: () => ({ syncTrrPrefs, roadEntry }), generateQI: () => ({}) },
    Services: { prefs },
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it when it builds a proxy info).
  giveTheEngine(routeScope);
  const route = load('SessionRoute.js', routeScope, ['deriveRoad', 'newProxyInfoFor', 'proxyForHost']);
  let nextUserContextId = 10;
  const modules = {
    Helper, deriveRoad: route.deriveRoad,
    GoneContexts: load('GoneContexts.js', {}, ['GoneContexts']).GoneContexts,
    ContextualIdentityService: {
      create: () => ({ userContextId: nextUserContextId++ }),
      remove() {},
      getPublicIdentities: () => [],
    },
    newProxyInfoFor: route.newProxyInfoFor,
    proxyForHost: route.proxyForHost,
  };
  const { TargetRegistry, BrowserContext } = load('TargetRegistry.js', {
    Ci, Cc: {}, Components: { results: Cr },
    ChromeUtils: { importESModule: () => modules, getAllDOMProcesses: () => [] },
    Services: {
      prefs,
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
  registry._browserRoad = null;
  registry._browserProxyDecided = false;
  registry._browserProxyListeners = [];
  registry._proxiesWithClashingAuthCacheKeys = new Set();
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  // A context with a browser context id has its own userContextId; the default
  // context (id undefined) is userContextId 0.
  const newContext = id => new BrowserContext(registry, id, false);
  return { registry, prefs, newContext };
}

// What the roads say about a user context id.
function covered(prefs, userContextId) {
  const tokens = proxiedOf(prefs).split(',');
  return tokens.includes('*') || tokens.includes(String(userContextId));
}

// After an event: for every live context, and for an id the registry does not
// know (the filter takes the browser proxy for it), the list agrees with the
// channel filter's view, and its text is the canonical form of the registry's
// state.
// `ended` are the ids of the contexts that closed with a proxy of their own: the filter still answers them with it (GoneContexts) and
// the list keeps them, for the life of the browser.
function assertMatches(registry, prefs, label, ended = []) {
  const contexts = [...registry._browserContextIdToBrowserContext.values()];
  for (const id of [...contexts.map(c => c.userContextId), ...ended, 4242]) {
    const proxied = registry.proxyFor('site.example', id) !== null;
    assert.equal(covered(prefs, id), proxied,
        `${label}: context ${id}, the filter says ${proxied}, the roads are '${prefs.user.get(ROADS)}'`);
    assert.equal(registry.proxyRecordFor(id) !== null, proxied, label);
  }
  const ids = [...new Set(contexts.filter(c => c._proxy).map(c => c.userContextId).concat(ended))].sort((a, b) => a - b);
  const expected = (registry._browserProxy ? ['*'] : []).concat(ids.map(String)).join(',');
  assert.equal(proxiedOf(prefs), expected, `${label}: canonical form`);
  assert.equal(prefs.user.has(ROADS), registry._browserRoad !== null || expected !== '', `${label}: absent when no road is known`);
  // The entries without IPv6: the record of each live context, the record GoneContexts kept for each ended one. Written with the roads.
  const records = contexts.filter(c => c._proxy).map(c => ({ userContextId: c.userContextId, proxy: c._proxy }))
      .concat(ended.map(id => ({ userContextId: id, proxy: registry.proxyRecordFor(id) })));
  const expectedNoV6 = [...new Set(records.filter(r => typeof r.proxy.road.exit.v6 !== 'string').map(r => r.userContextId))]
      .sort((a, b) => a - b).join(',');
  assert.equal(lackingOf(prefs, 'v6'), expectedNoV6, `${label}: the entries without IPv6`);
  // The entries without IPv4: only a record that says `road.exit.v4: false` lacks the token.
  const expectedNoV4 = [...new Set(records.filter(r => r.proxy.road.exit.v4 === false).map(r => r.userContextId))]
      .sort((a, b) => a - b).join(',');
  assert.equal(lackingOf(prefs, 'v4'), expectedNoV4, `${label}: the entries without IPv4`);
  assert.equal(prefs.user.has('network.trr.mode'), false, `${label}: no global mode`);
}

// The writer of the roads (TrrPrefs.js, roadsFor) is a pure function of the browser proxy and its road and of the contexts that have a
// proxy of their own: the keys with a proxy are `*` when the browser has one, then the ids ascending, once each; the families of each
// entry are those of the road of its proxy (`proxied` and `lacking` read them back from the string).
test('roadsFor: the pure function, the keys with a proxy', () => {
  const { roadsFor } = trrModule(fakePrefs());
  assert.equal(typeof roadsFor, 'function', 'TrrPrefs.js has no roadsFor: nothing writes the roads');
  const p = proxy('gw.example');
  const ctx = (userContextId, withProxy) => ({ userContextId, proxy: withProxy ? p : null });
  const keys = (browserProxy, contexts) => proxied(roadsFor(browserProxy, browserProxy && p.road, contexts));
  assert.equal(keys(null, []), '');
  assert.equal(keys(p, []), '*');
  assert.equal(keys(null, [ctx(7, true)]), '7');
  assert.equal(keys(null, [ctx(7, false), ctx(8, false)]), '', 'contexts without a proxy are not listed');
  assert.equal(keys(p, [ctx(12, true), ctx(3, true), ctx(9, false)]), '*,3,12', '* first, ids ascending');
  assert.equal(keys(null, [ctx(10, true), ctx(2, true)]), '2,10', 'numeric, not lexical');
  assert.equal(keys(null, [ctx(0, true), ctx(5, true)]), '0,5', 'the default context is 0');
  assert.equal(keys(p, [ctx(5, true), ctx(5, true)]), '*,5', 'once each');
  assert.equal(keys(null, new Set([ctx(1, true)])), '1', 'any iterable');
  // Equal states give equal strings, whatever the order they arrive in.
  assert.equal(roadsFor(null, null, [ctx(4, true), ctx(2, true), ctx(9, true)]),
      roadsFor(null, null, [ctx(9, true), ctx(4, true), ctx(2, true)]));
});

test('roadsFor: the entries without IPv6', () => {
  const { roadsFor } = trrModule(fakePrefs());
  const ctx = (userContextId, proxy) => ({ userContextId, proxy });
  const noV6 = contexts => lacking(roadsFor(null, null, contexts), 'v6');
  const has = proxy('a', { v6: true });
  const none = proxy('b', { v6: false });
  const silent = proxy('c');
  assert.equal(noV6([]), '');
  assert.equal(noV6([ctx(7, has)]), '', 'IPv6: not listed');
  assert.equal(noV6([ctx(7, none)]), '7', 'v6 false: listed');
  assert.equal(noV6([ctx(7, silent)]), '7', 'v6 not said true: listed');
  assert.equal(noV6([ctx(7, null)]), '', 'no proxy of its own: not listed');
  assert.equal(noV6([ctx(10, none), ctx(2, silent), ctx(5, has), ctx(2, none)]), '2,10', 'numeric, once each');
  assert.equal(noV6(new Set([ctx(1, none)])), '1', 'any iterable');
  assert.equal(roadsFor(null, null, [ctx(4, none), ctx(2, none), ctx(9, none)]),
      roadsFor(null, null, [ctx(9, none), ctx(2, none), ctx(4, none)]), 'equal states, equal strings');
});

test('roadsFor: the entries without IPv4', () => {
  const { roadsFor } = trrModule(fakePrefs());
  assert.equal(typeof roadsFor, 'function', 'TrrPrefs.js has no roadsFor: no entry says whether the exit of a context has no IPv4');
  const ctx = (userContextId, proxy) => ({ userContextId, proxy });
  const noV4 = contexts => lacking(roadsFor(null, null, contexts), 'v4');
  const has = proxy('a', { v4: true });
  // A road has a family (Juggler refuses one with none): an exit without IPv4 has IPv6.
  const none = proxy('b', { v4: false, v6: true });
  const silent = proxy('c');
  assert.equal(noV4([]), '');
  assert.equal(noV4([ctx(7, has)]), '', 'IPv4: not listed');
  assert.equal(noV4([ctx(7, none)]), '7', 'v4 false: listed');
  assert.equal(noV4([ctx(7, silent)]), '', 'v4 not said false: an exit with IPv4, not listed (the opposite of v6)');
  assert.equal(noV4([ctx(7, null)]), '', 'no proxy of its own: not listed');
  assert.equal(noV4([ctx(10, none), ctx(2, none), ctx(5, has), ctx(2, none), ctx(3, silent)]), '2,10', 'numeric, once each');
  assert.equal(noV4(new Set([ctx(1, none)])), '1', 'any iterable');
  assert.equal(roadsFor(null, null, [ctx(4, none), ctx(2, none), ctx(9, none)]),
      roadsFor(null, null, [ctx(9, none), ctx(4, none), ctx(2, none)]), 'equal states, equal strings');
});

test('after every event the list without IPv4 is what the records say, ended contexts included', async () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'start');
  const a = newContext('a');
  a.setProxy(proxy('a.example', { v4: true }));
  assertMatches(registry, prefs, 'a has IPv4');
  const b = newContext('b');
  b.setProxy(proxy('b.example', { v4: false, v6: true }));
  assertMatches(registry, prefs, 'b has none');
  assert.equal(lackingOf(prefs, 'v4'), String(b.userContextId));
  const c = newContext('c');
  c.setProxy(proxy('c.example'));
  assertMatches(registry, prefs, 'c says nothing: it has IPv4');
  assert.equal(lackingOf(prefs, 'v4'), String(b.userContextId), 'a client that does not send v4 changes nothing');
  registry.setBrowserProxy(launch('gw.example', { v4: false }));
  assertMatches(registry, prefs, 'launch proxy: not in the list without IPv4');
  a.setProxy(proxy('a.example', { v4: false, v6: true }));
  assertMatches(registry, prefs, 'a lost its IPv4');
  assert.equal(lackingOf(prefs, 'v4'), `${a.userContextId},${b.userContextId}`);
  b.setProxy(proxy('b.example', { v4: true }));
  assertMatches(registry, prefs, 'b gained IPv4');
  assert.equal(lackingOf(prefs, 'v4'), String(a.userContextId));
  await a.destroy();
  assertMatches(registry, prefs, 'a ended without IPv4', [a.userContextId]);
  assert.equal(lackingOf(prefs, 'v4'), String(a.userContextId), 'an ended context keeps the family its record said');
  await b.destroy();
  assertMatches(registry, prefs, 'b ended with IPv4', [a.userContextId, b.userContextId]);
  assert.equal(lackingOf(prefs, 'v4'), String(a.userContextId));
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'launch proxy removed, two ended contexts remain', [a.userContextId, b.userContextId]);
});

test('after every event the list without IPv6 is what the records say, ended contexts included', async () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'start');
  const a = newContext('a');
  a.setProxy(proxy('a.example', { v6: true }));
  assertMatches(registry, prefs, 'a has IPv6');
  const b = newContext('b');
  b.setProxy(proxy('b.example', { v6: false }));
  assertMatches(registry, prefs, 'b has none');
  assert.equal(lackingOf(prefs, 'v6'), String(b.userContextId));
  registry.setBrowserProxy(launch('gw.example', { v6: false }));
  assertMatches(registry, prefs, 'launch proxy: not in the list without IPv6');
  a.setProxy(proxy('a.example', { v6: false }));
  assertMatches(registry, prefs, 'a lost its IPv6');
  assert.equal(lackingOf(prefs, 'v6'), `${a.userContextId},${b.userContextId}`);
  b.setProxy(proxy('b.example', { v6: true }));
  assertMatches(registry, prefs, 'b gained IPv6');
  assert.equal(lackingOf(prefs, 'v6'), String(a.userContextId));
  await a.destroy();
  assertMatches(registry, prefs, 'a ended without IPv6', [a.userContextId]);
  assert.equal(lackingOf(prefs, 'v6'), String(a.userContextId), 'an ended context keeps the family its record said');
  await b.destroy();
  assertMatches(registry, prefs, 'b ended with IPv6', [a.userContextId, b.userContextId]);
  assert.equal(lackingOf(prefs, 'v6'), String(a.userContextId));
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'launch proxy removed, two ended contexts remain', [a.userContextId, b.userContextId]);
});

test('after every event the list is what the channel filter says', async () => {
  const { registry, prefs, newContext } = session();
  assertMatches(registry, prefs, 'start');
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'setNoBrowserProxy');

  const a = newContext('a');
  assertMatches(registry, prefs, 'context created');
  a.setProxy(proxy('a.example'));
  assertMatches(registry, prefs, 'a.setProxy');
  assert.equal(proxiedOf(prefs), String(a.userContextId));
  a.setProxy(proxy('a2.example'));
  assertMatches(registry, prefs, 'a.setProxy replaced');

  const b = newContext('b');
  b.setProxy(proxy('b.example'));
  assertMatches(registry, prefs, 'b.setProxy');
  assert.equal(proxiedOf(prefs), `${a.userContextId},${b.userContextId}`);

  registry.setBrowserProxy(launch('gw.example'));
  assertMatches(registry, prefs, 'launch proxy + two context proxies');
  assert.equal(proxiedOf(prefs), `*,${a.userContextId},${b.userContextId}`);

  const c = newContext('c');
  assertMatches(registry, prefs, 'context without its own proxy under the launch proxy');
  assert.equal(covered(prefs, c.userContextId), true, 'covered through *');

  registry.setBrowserProxy(launch('gw2.example'));
  assertMatches(registry, prefs, 'launch proxy replaced');

  await a.destroy();
  const ended = [a.userContextId];
  assertMatches(registry, prefs, 'a destroyed', ended);
  registry.setNoBrowserProxy(roadOf());
  assertMatches(registry, prefs, 'launch proxy removed, b still has one, a ended with one', ended);
  assert.equal(proxiedOf(prefs), `${a.userContextId},${b.userContextId}`);
  assert.equal(covered(prefs, c.userContextId), false, 'c is native again');

  await c.destroy();
  assertMatches(registry, prefs, 'c destroyed (no proxy of its own: not kept)', ended);
  await b.destroy();
  ended.push(b.userContextId);
  assertMatches(registry, prefs, 'every context gone: the two that had a proxy stay proxied', ended);
  assert.equal(proxiedOf(prefs), `${a.userContextId},${b.userContextId}`);
});

test('the default context (userContextId 0) is a token like any other', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const defaultContext = newContext(undefined);
  assert.equal(defaultContext.userContextId, 0);
  defaultContext.setProxy(proxy('d.example'));
  assert.equal(proxiedOf(prefs), '0');
  assertMatches(registry, prefs, 'default context proxy');
  const other = newContext('x');
  other.setProxy(proxy('x.example'));
  assert.equal(proxiedOf(prefs), `0,${other.userContextId}`);
  assertMatches(registry, prefs, 'default + other');
});

test('an event that does not change the state writes nothing', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  const one = newContext('one');
  one.setProxy(proxy('gw.example'));
  prefs.log.length = 0;
  registry.setBrowserProxy(launch('gw.example', { port: 4 }));
  one.setProxy(proxy('gw.example', { port: 5 }));
  assert.deepEqual(prefs.log, []);
  assertMatches(registry, prefs, 'same state');
});

test('the list is already right when the hold on proxied channels is lifted', () => {
  const { registry, prefs } = session();
  const seen = [];
  registry.onBrowserProxyDecided(() => seen.push(proxiedOf(prefs)));
  registry.setBrowserProxy(launch('gw.example'));
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(seen, ['*', '']);
});

test('the list is written in the turn that stores the proxy: no lookup can fall between the two', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const context = newContext('ctx');
  // At the instant the list is written the registry already answers for the new
  // proxy, and after the call returns the list says the same. Nothing is awaited.
  let atWrite = null;
  prefs.fail.on = (kind, name) => {
    if (kind === 'set' && name === ROADS)
      atWrite = registry.proxyFor('site.example', context.userContextId) !== null;
    return false;
  };
  prefs.log.length = 0;
  context.setProxy(proxy('c.example'));
  assert.equal(atWrite, true);
  assertMatches(registry, prefs, 'after');
  // The names that a proxied context must not send over DoH are written before the roads.
  // The family of its exit is in the same entry, so the engine knows it when the roads say the context is proxied.
  assert.deepEqual(prefs.log.map(e => e[1]), [NAMES, ROADS]);
});

// A write that throws refuses the command and the registry goes back; the two
// prefs go back with it, whichever one failed.
test('a pref write that throws: the proxy is refused and the list is what the restored registry says', async () => {
  for (const target of [NAMES, ROADS]) {
    const { registry, prefs, newContext } = session();
    registry.setNoBrowserProxy(roadOf());
    const a = newContext('a');
    a.setProxy(proxy('a.example'));
    registry.setBrowserProxy(launch('gw.example'));
    const b = newContext('b');
    assertMatches(registry, prefs, `${target}: before`);
    const before = new Map(prefs.user);

    prefs.fail.on = (kind, name) => kind === 'set' && name === target;
    // v4 false: the proxy of b changes the entries without IPv4 too, and they are written with the roads.
    assert.throws(() => b.setProxy(proxy('b.example', { v4: false, v6: true })), /NS_ERROR_FAILURE/, target);
    assert.equal(b._proxy, null);
    assert.deepEqual(values(prefs.user), values(before), `${target}: prefs rolled back after a refused context proxy`);
    assertMatches(registry, prefs, `${target}: after refused context proxy`);

    // Replacing the launch proxy by another name changes the names, not the list.
    if (target === NAMES) {
      assert.throws(() => registry.setBrowserProxy(launch('other.example')), /NS_ERROR_FAILURE/, target);
      assert.equal(registry._browserProxy.host, 'gw.example', 'the previous launch proxy is back');
      assert.deepEqual(values(prefs.user), values(before), `${target}: prefs rolled back after a refused launch proxy`);
      assertMatches(registry, prefs, `${target}: after refused launch proxy`);
    }
    prefs.fail.on = null;
    await b.destroy();
  }
});

test('a pref write that throws on the first proxy leaves no entry of a proxy behind', () => {
  for (const target of [NAMES, ROADS]) {
    const { registry, prefs, newContext } = session();
    registry.setNoBrowserProxy(roadOf());
    const context = newContext('a');
    prefs.fail.on = (kind, name) => kind === 'set' && name === target;
    assert.throws(() => context.setProxy(proxy('a.example')), /NS_ERROR_FAILURE/);
    assert.throws(() => registry.setBrowserProxy(launch('gw.example')), /NS_ERROR_FAILURE/);
    assert.deepEqual([...prefs.user.keys()].filter(k => k.startsWith('network.trr.') && k !== 'network.trr.uri'), [ROADS], target);
    assert.equal(prefs.user.get(ROADS), DIRECT, target);
    assertMatches(registry, prefs, target);
  }
});

test('a clear that throws while the last proxy leaves: the proxy stays and so do the roads', () => {
  // The roads are not cleared but written (the direct entry), and first: it is the write that fails for them.
  for (const target of [NAMES, ROADS]) {
    const { registry, prefs } = session();
    registry.setBrowserProxy(launch('gw.example'));
    const before = new Map(prefs.user);
    prefs.fail.on = (kind, name) => kind === (target === ROADS ? 'set' : 'clear') && name === target;
    assert.throws(() => registry.setNoBrowserProxy(roadOf()), /NS_ERROR_FAILURE/);
    assert.equal(registry._browserProxy.host, 'gw.example', 'the proxy is back');
    assert.deepEqual(values(prefs.user), values(before), `${target}: the roads are not left cleared under a live proxy`);
    assertMatches(registry, prefs, target);
  }
});

test('a context proxy that cannot be expressed (or is null) refuses and changes no list', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  const context = newContext('a');
  const before = new Map(prefs.user);
  assert.throws(() => context.setProxy(proxy('x.example', { type: 'refused' })), /NOT_IMPLEMENTED/);
  assert.throws(() => context.setProxy(null));
  assert.equal(context._proxy, null);
  assert.deepEqual(values(prefs.user), values(before));
  assertMatches(registry, prefs, 'refused');
});

test("without the core's declaration no list is written and the command is refused", () => {
  const { registry, prefs, newContext } = session();
  prefs.user.delete('network.trr.uri');
  const context = newContext('a');
  assert.throws(() => context.setProxy(proxy('a.example')), /network\.trr\.uri/);
  assert.throws(() => registry.setBrowserProxy(launch('gw.example')), /network\.trr\.uri/);
  assert.equal(prefs.user.has(ROADS), false);
  assertMatches(registry, prefs, 'refused');
});

// The only places a proxy of a context is stored are the ones that sync.
test('every event that changes a proxy is wired to the one sync, and nothing else stores a context proxy', () => {
  const text = read('TargetRegistry.js');
  const between = (from, to) => text.slice(text.indexOf(from), text.indexOf(to, text.indexOf(from)));
  for (const [from, to] of [
    ['  _decideRoad(proxy, road, doh) {', '  // Whether the proxy of the default context'],
    ['  setProxy(proxy) {', '  setIgnoreHTTPSErrors('],
    ['  async destroy() {', '  async setServiceWorkersBlocked('],
  ])
    assert.match(between(from, to), /_deriveRoad\(\)/, from);
  // The two commands of the browser's road go through the one that derives it.
  assert.match(between('  setBrowserProxy(proxy) {', '  setNoBrowserProxy(road) {'), /this\._decideRoad\(proxy, proxy\.road, /);
  assert.match(between('  setNoBrowserProxy(road) {', '  _decideRoad(proxy, road, doh) {'), /this\._decideRoad\(null, road, undefined\)/);
  // _proxy is assigned in the constructor (null), in setProxy and in its roll back: nowhere else.
  const assigns = text.match(/\._proxy\s*=[^=]/g) || [];
  assert.equal(assigns.length, 3, `${assigns.length} assignments of ._proxy`);
  assert.match(between('    this._proxy = null;', '    this.removeOnDetach'), /^    this\._proxy = null;/);
  // The carried data is the one the filter reads: userContextId and _proxy of each live context.
  const present = between('  _proxiesPresent() {', '  _deriveRoad() {');
  assert.match(present, /_browserContextIdToBrowserContext\.values\(\)/);
  assert.match(present, /userContextId: bc\.userContextId, proxy: bc\._proxy/);
  assert.match(present, /browserProxy: this\._browserProxy/);
  const filter = between('  proxyRecordFor(userContextId) {', '  defaultContext() {');
  assert.match(filter, /browserContext\._proxy\) \|\| GoneContexts\.recordFor\(userContextId\) \|\| this\._browserProxy/);
});

test('nothing in the Juggler writes network.trr.mode', () => {
  const walk = dir => fs.readdirSync(path.join(ROOT, dir), { withFileTypes: true }).flatMap(e =>
    e.isDirectory() ? (e.name === 'tests' ? [] : walk(path.join(dir, e.name))) : [path.join(dir, e.name)]);
  const files = walk('.').filter(f => /\.(js|jsm|mjs)$/.test(f));
  const mentions = files.filter(f => /network\.trr\.mode/.test(read(f)));
  assert.deepEqual(mentions, ['TrrPrefs.js'], 'only TrrPrefs.js names the pref, to clear a leftover');
  const text = read('TrrPrefs.js');
  // MODE_PREF is read and cleared, never set.
  for (const m of text.matchAll(/\b(\w+)\(([^)]*MODE_PREF[^)]*)\)/g))
    assert.match(m[1], /^(prefHasUserValue|getIntPref|clearUserPref)$/, m[0]);
  assert.doesNotMatch(text, /set(Int|Bool|String)Pref\(\s*MODE_PREF/);
  assert.doesNotMatch(text, /\[\s*MODE_PREF\s*,/, 'not part of the state it writes');
});
