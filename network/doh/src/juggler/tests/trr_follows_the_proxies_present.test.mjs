// The DoH state of the session follows the proxies the engine received.
//
// Names are resolved by the browser itself (TRR, one resolver over the session
// proxy), never by the host's resolver. The core declares the provider
// (network.trr.uri and network.trr.bootstrapAddr, user prefs); the engine
// publishes the excluded names and the roads (network.trr.stealth.roads: one entry
// for the browser and one for each context that has a proxy, with the families of
// its exit; read by the resolver hook per lookup, by StealthExitFamily.cpp and by
// the engine for the DoH name)
// from the proxies and the roads it receives (SessionRoute.deriveRoad, TrrPrefs.js), at each event that changes the set: the
// browser proxy, a context proxy, a context that ends. No global
// network.trr.mode is written. A session whose proxy comes per context
// (Browser.setContextProxy, launch without proxy) is covered too.
//
// The real TargetRegistry, BrowserContext, SessionRoute.deriveRoad and TrrPrefs run here on stubs.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { execFileSync } from 'node:child_process';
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

// The user values of a pref branch, and the order of the writes.
function fakePrefs() {
  const user = new Map();
  const log = [];
  const need = name => {
    if (!user.has(name))
      throw new Error('NS_ERROR_UNEXPECTED ' + name);
    return user.get(name);
  };
  return {
    user, log,
    prefHasUserValue: name => user.has(name),
    getIntPref: need, getBoolPref: need,
    // Like Services.prefs: the fallback answers when nothing has a value.
    getStringPref: (name, fallback) => user.has(name) || fallback === undefined ? need(name) : fallback,
    setIntPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    setStringPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    setBoolPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    clearUserPref: name => { log.push(['clear', name]); user.delete(name); },
  };
}

const URI = 'https://mozilla.cloudflare-dns.com/dns-query';
const BOOTSTRAP = '162.159.61.4';

// The provider is the core's; the other two prefs are the engine's.
const DECLARED = ['network.trr.uri', 'network.trr.bootstrapAddr'];

const ROADS = 'network.trr.stealth.roads';
const FORMS = 'name,address';

// The entry of a road in the roads pref: the type of the proxy, the forms (all accepted here), `v4` unless the exit has none, `v6` only
// when the exit has IPv6.
const V6 = '2001:db8::1';
const entry = (key, { type = 'socks5', v4 = true, v6 = false } = {}) =>
  `${key}=${[type, FORMS, v4 ? 'v4' : null, v6 ? `v6:${V6}` : null].filter(Boolean).join(',')}`;
// The entry of the direct line (Browser.setNoBrowserProxy with the road of the home line of these tests): no type.
const DIRECT = '*=name,address,v4';

// What the roads pref says, read back as the three lists the engine used to publish: the keys that have a proxy (`*` first, then the
// ids ascending), and the ids of the contexts of their own whose entry lacks `v6`, or `v4`. The entries without a type are the direct line.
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

function trr(prefs) {
  return Object.fromEntries([...prefs.user]
      .filter(([k]) => k.startsWith('network.trr.') && !DECLARED.includes(k)));
}

function loadTrr(prefs) {
  // URL is a global of a Gecko module, and of node; a bare vm context has neither.
  return load('TrrPrefs.js', { Services: { prefs }, URL }, ['syncTrrPrefs', 'roadEntry']);
}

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

// A registry and its contexts, as the constructor leaves them.
// `declared` emulates the core's declaration of the provider.
function session({ declared = true } = {}) {
  const prefs = fakePrefs();
  if (declared) {
    prefs.user.set('network.trr.uri', URI);
    prefs.user.set('network.trr.bootstrapAddr', BOOTSTRAP);
  }
  const { syncTrrPrefs, roadEntry } = loadTrr(prefs);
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
  const newContext = id => new BrowserContext(registry, id, false);
  return { registry, prefs, newContext };
}

test('launch proxy only: the two prefs are user values and the proxy name is excluded', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('gw.example'));
  assert.deepEqual(trr(prefs), {
    'network.trr.stealth.roads': entry('*', { v6: true }),
    'network.trr.excluded-domains': 'gw.example',
  });
  assert.equal(prefs.user.has('network.trr.mode'), false, 'no global mode');
});

test('context proxy only (launch without proxy): the session resolves by DoH too', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(prefs), { [ROADS]: DIRECT }, 'no proxy yet: retail default, only the direct entry of the browser written');
  const context = newContext('ctx-1');
  context.setProxy(proxy('ctx.example'));
  assert.equal(prefs.user.get(ROADS), `${DIRECT};${entry(context.userContextId)}`);
  assert.equal(proxiedOf(prefs), String(context.userContextId), 'only the context is proxied');
  assert.equal(lackingOf(prefs, 'v6'), String(context.userContextId), 'a proxy that does not say v6 has no IPv6 exit');
  assert.equal(prefs.user.has('network.trr.exclude-etc-hosts'), false, 'the hosts file stays Mozilla\'s default');
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'ctx.example');
  assert.equal(prefs.user.has('network.trr.mode'), false, 'no global mode');
});

test('both: browser proxy and context proxy, names of both excluded, sorted', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('zeta.example'));
  newContext('ctx-1').setProxy(proxy('alpha.example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'alpha.example,zeta.example');
  assert.match(proxiedOf(prefs), /^\*,\d+$/);
});

test('names of two contexts are both excluded, and one name once', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  newContext('ctx-1').setProxy(proxy('b.example'));
  newContext('ctx-2').setProxy(proxy('a.example'));
  newContext('ctx-3').setProxy(proxy('b.example', { port: 1081 }));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'a.example,b.example');
});

test('a proxy given by IP (v4, v6, bracketed) is not excluded; one given by name is', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('203.0.113.7'));
  assert.equal(prefs.user.get(ROADS), entry('*', { v6: true }), 'an IP proxy still turns DoH on');
  assert.equal(prefs.user.get('network.trr.excluded-domains'), '');
  newContext('ctx-1').setProxy(proxy('2001:db8::1'));
  newContext('ctx-2').setProxy(proxy('[2001:db8::2]'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), '');
  newContext('ctx-3').setProxy(proxy('Gw.Example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'gw.example');
});

// The DNS suffix match of network.trr.excluded-domains compares the ASCII name
// a lookup carries, so the list holds the ASCII (punycode, lowercase) form.
test('the excluded name is lowercase', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('GW.Example.COM'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'gw.example.com');
});

test('an internationalised proxy name is written in its punycode form', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('proxy.b\u00fccher.example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'proxy.xn--bcher-kva.example');
  newContext('ctx-1').setProxy(proxy('PROXY.B\u00dcCHER.example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'proxy.xn--bcher-kva.example',
      'the same name in another case and spelling is one entry');
});

test('a proxy name that is already punycode is kept as it is', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('proxy.xn--bcher-kva.example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'proxy.xn--bcher-kva.example');
  assert.equal(prefs.user.get(ROADS), entry('*', { v6: true }));
});

test('an IPv6 literal with brackets is not a name, however it is spelled', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('[2001:DB8::1]'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), '');
  newContext('ctx-1').setProxy(proxy('[::1]'));
  newContext('ctx-2').setProxy(proxy('[::ffff:203.0.113.7]'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), '');
  assert.equal(prefs.user.get(ROADS), [entry('*', { v6: true }), ...[...registry._browserContextIdToBrowserContext.values()]
      .map(c => entry(c.userContextId))].join(';'));
});

test('the trailing dot of a fully qualified proxy name is not written', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('Gw.Example.'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'gw.example');
  newContext('ctx-1').setProxy(proxy('gw.example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'gw.example', 'one entry for both spellings');
});

test('a name the URL parser refuses keeps its lowercased form', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('Bad Name.Example'));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'bad name.example');
});

// A profile restarted with the previous session's engine-owned prefs.
const STALE = () => ({
  'network.trr.stealth.roads': entry('*', { v6: true }),
  'network.trr.excluded-domains': 'old.example',
});

test("a profile that still has the previous session's TRR prefs and a launch that sends setNoBrowserProxy first: the two names are cleared and the roads say the direct line, the provider is untouched", () => {
  const { registry, prefs } = session();
  for (const [name, value] of Object.entries(STALE()))
    prefs.user.set(name, value);
  prefs.log.length = 0;
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(prefs), { [ROADS]: DIRECT });
  assert.deepEqual(prefs.log.map(e => e[0]), ['set', 'clear']);
  assert.deepEqual(prefs.log.filter(([, name]) => DECLARED.includes(name)), []);
  assert.equal(prefs.user.get('network.trr.uri'), URI);
  assert.equal(prefs.user.get('network.trr.bootstrapAddr'), BOOTSTRAP);
});

test("a profile with the previous session's TRR prefs and a first setBrowserProxy of a different proxy: excluded-domains is recomputed", () => {
  const { registry, prefs } = session();
  for (const [name, value] of Object.entries(STALE()))
    prefs.user.set(name, value);
  prefs.log.length = 0;
  registry.setBrowserProxy(launch('new.example'));
  assert.deepEqual(trr(prefs), {
    'network.trr.stealth.roads': entry('*', { v6: true }),
    'network.trr.excluded-domains': 'new.example',
  });
  assert.deepEqual(prefs.log, [['set', 'network.trr.excluded-domains', 'new.example']],
      'only the pref whose value differs is written');
  assert.equal(prefs.user.get('network.trr.uri'), URI);
  assert.equal(prefs.user.get('network.trr.bootstrapAddr'), BOOTSTRAP);
});

test('a context that ends stays in the set: what it left in flight still resolves through its proxy', async () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  const one = newContext('ctx-1');
  one.setProxy(proxy('one.example'));
  const two = newContext('ctx-2');
  two.setProxy(proxy('two.example'));
  const before = trr(prefs);
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'gw.example,one.example,two.example');
  await one.destroy();
  // A beacon sent as the context closed, an OCSP request, a retry: their lookups come after the destroy, and the resolver decides
  // from this list alone. Dropped from it, the context's names went to the host's resolver (hunt 43733181674, 10/10 on Linux and
  // Windows). Its proxy name stays excluded from DoH, since its requests still leave by that proxy (GoneContexts).
  assert.deepEqual(trr(prefs), before);
  assert.equal(prefs.user.get(ROADS), [entry('*', { v6: true }), entry(one.userContextId), entry(two.userContextId)].join(';'));
});

test('no proxy ever: only the direct entry of the browser; a context that had a proxy keeps its entry for the life of the browser', async () => {
  const fresh = session();
  fresh.registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(fresh.prefs), { [ROADS]: DIRECT }, 'retail without proxy is the default');
  fresh.registry.setBrowserProxy(launch('gw.example'));
  assert.equal(fresh.prefs.user.get(ROADS), entry('*', { v6: true }));
  fresh.registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(fresh.prefs), { [ROADS]: DIRECT }, 'the browser proxy removed, and no context ever had one: the names cleared, the direct entry left');

  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const context = newContext('ctx-1');
  context.setProxy(proxy('ctx.example'));
  assert.equal(proxiedOf(prefs), String(context.userContextId));
  await context.destroy();
  assert.equal(proxiedOf(prefs), String(context.userContextId), 'the ended context is still proxied');
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'ctx.example');
});

test('setNoBrowserProxy with a context proxy still present leaves DoH on', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  newContext('ctx-1').setProxy(proxy('ctx.example'));
  const context = [...registry._browserContextIdToBrowserContext.values()].find(c => c._proxy);
  registry.setNoBrowserProxy(roadOf());
  assert.equal(prefs.user.get(ROADS), `${DIRECT};${entry(context.userContextId)}`);
  assert.equal(proxiedOf(prefs), String(context.userContextId));
  assert.equal(prefs.user.get('network.trr.excluded-domains'), 'ctx.example');
});

test('setNoBrowserProxy with no context proxy: mode stays the default', () => {
  const { registry, prefs, newContext } = session();
  newContext('ctx-1');
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(prefs), { [ROADS]: DIRECT });
  assert.equal(proxiedOf(prefs), '', 'no key has a proxy');
});

test('Browser.setBrowserProxy writes the prefs before it lifts the hold', () => {
  const { registry, prefs } = session();
  const seen = [];
  registry.onBrowserProxyDecided(() => seen.push(trr(prefs)));
  registry.setBrowserProxy(launch('gw.example'));
  assert.equal(seen.length, 1);
  assert.equal(seen[0][ROADS], entry('*', { v6: true }));
  assert.equal(seen[0]['network.trr.excluded-domains'], 'gw.example');
  // The same for the explicit no-proxy decision: cleared before the hold lifts.
  seen.length = 0;
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(seen, [{ [ROADS]: DIRECT }]);
});

test('a proxy the engine refuses touches no pref and does not lift the hold', () => {
  const { registry, prefs, newContext } = session();
  let lifted = 0;
  registry.onBrowserProxyDecided(() => lifted++);
  assert.throws(() => registry.setBrowserProxy(launch('gw.example', { type: 'refused' })), /NOT_IMPLEMENTED/);
  assert.throws(() => newContext('ctx-1').setProxy(proxy('c.example', { type: 'refused' })), /NOT_IMPLEMENTED/);
  assert.deepEqual(trr(prefs), {});
  assert.equal(lifted, 0);
});

test('a pref that cannot be written refuses the command and leaves the proxy unset', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  let thrown = 0;
  prefs.setStringPref = () => { thrown++; throw new Error('NS_ERROR_FAILURE'); };
  const context = newContext('ctx-1');
  assert.throws(() => context.setProxy(proxy('c.example')), /NS_ERROR_FAILURE/);
  assert.equal(context._proxy, null, 'a proxy with no DoH behind it would leak the names');
  assert.throws(() => registry.setBrowserProxy(launch('gw.example')), /NS_ERROR_FAILURE/);
  assert.equal(registry._browserProxy, null);
  assert.ok(thrown >= 1, 'the injected fault was reached: the sync still writes a string pref');
});

test('the sync is idempotent: it writes only the prefs whose value changes', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  const written = prefs.log.length;
  registry.setBrowserProxy(launch('gw.example', { port: 9999 }));
  assert.equal(prefs.log.length, written, 'same state, no write');
  const one = newContext('ctx-1');
  one.setProxy(proxy('gw.example'));
  assert.deepEqual(prefs.log.slice(written), [
    ['set', ROADS, `${entry('*', { v6: true })};${entry(one.userContextId)}`],
  ], 'the same name, a new context: only the roads change');
  const again = prefs.log.length;
  one.setProxy(proxy('gw.example', { port: 9999 }));
  assert.equal(prefs.log.length, again, 'same state, no write');
  const two = newContext('ctx-2');
  two.setProxy(proxy('other.example'));
  assert.deepEqual(prefs.log.slice(again), [
    ['set', 'network.trr.excluded-domains', 'gw.example,other.example'],
    ['set', ROADS, [entry('*', { v6: true }), entry(one.userContextId), entry(two.userContextId)].join(';')],
  ], 'the names first, the roads last');
});

test('the roads are the last pref written when DoH turns on and the first written when it turns off', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('gw.example'));
  assert.equal(prefs.log.at(-1)[1], ROADS);
  assert.equal(prefs.log.at(-2)[1], 'network.trr.excluded-domains', 'the names just before the roads');
  assert.equal(prefs.log.length, 2);
  prefs.log.length = 0;
  registry.setNoBrowserProxy(roadOf());
  assert.equal(prefs.log[0][1], ROADS);
  assert.equal(prefs.log[1][1], 'network.trr.excluded-domains', 'the names right after the roads');
  assert.deepEqual(prefs.log.map(e => e[0]), ['set', 'clear']);
});

// network.trr.mode is nobody's but the user's: the DoH service stays in mode 0
// and the resolver hook chooses per lookup.
test('the engine never writes network.trr.mode, whatever the events', async () => {
  const { registry, prefs, newContext } = session();
  const context = newContext('ctx-1');
  registry.setBrowserProxy(launch('gw.example'));
  context.setProxy(proxy('ctx.example'));
  registry.setNoBrowserProxy(roadOf());
  await context.destroy();
  assert.deepEqual(prefs.log.filter(([, name]) => name === 'network.trr.mode'), []);
  assert.equal(prefs.user.has('network.trr.mode'), false);
});

test('a mode set by something else is not touched', () => {
  for (const mode of [0, 2, 5]) {
    const { registry, prefs } = session();
    prefs.user.set('network.trr.mode', mode);
    registry.setBrowserProxy(launch('gw.example'));
    registry.setNoBrowserProxy(roadOf());
    assert.equal(prefs.user.get('network.trr.mode'), mode);
    assert.deepEqual(prefs.log.filter(([, name]) => name === 'network.trr.mode'), []);
  }
});

// Earlier versions wrote mode 3 while a proxy existed; a profile that keeps it
// would send every lookup over DoH and the per-lookup choice would never run.
test('a mode 3 left by an earlier version is cleared at the first sync, with or without a proxy', () => {
  for (const event of [r => r.setNoBrowserProxy(roadOf()), r => r.setBrowserProxy(launch('gw.example'))]) {
    const { registry, prefs } = session();
    prefs.user.set('network.trr.mode', 3);
    event(registry);
    assert.equal(prefs.user.has('network.trr.mode'), false);
    assert.deepEqual(prefs.log[0], ['clear', 'network.trr.mode']);
  }
});

test('a mode 3 is left alone when the provider is not declared by the core', () => {
  const { registry, prefs } = session({ declared: false });
  prefs.user.set('network.trr.mode', 3);
  registry.setNoBrowserProxy(roadOf());
  assert.equal(prefs.user.get('network.trr.mode'), 3);
});

test('the engine never writes or clears the provider the core declared', () => {
  const { registry, prefs, newContext } = session();
  const touched = () => prefs.log.filter(([, name]) => DECLARED.includes(name));
  registry.setBrowserProxy(launch('gw.example'));
  newContext('ctx-1').setProxy(proxy('ctx.example'));
  registry.setNoBrowserProxy(roadOf());
  registry.setBrowserProxy(launch('gw.example', { port: 9999 }));
  assert.deepEqual(touched(), []);
  registry.setNoBrowserProxy(roadOf());
  assert.match(proxiedOf(prefs), /^\d+$/, 'a context proxy is still present');
  assert.equal(prefs.user.get('network.trr.uri'), URI);
  assert.equal(prefs.user.get('network.trr.bootstrapAddr'), BOOTSTRAP);
});

// The hosts file of the machine is read as retail Firefox reads it: the pref that says so keeps Mozilla's default.
test('the engine never writes or clears network.trr.exclude-etc-hosts', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example'));
  newContext('ctx-1').setProxy(proxy('ctx.example'));
  registry.setNoBrowserProxy(roadOf());
  registry.setNoBrowserProxy(roadOf());
  assert.ok(prefs.log.length > 0, 'the engine wrote nothing: the log does not see its writes');
  assert.deepEqual(prefs.log.filter(([, name]) => name === 'network.trr.exclude-etc-hosts'), []);
});

test('with every proxy gone the names are cleared, the roads say the direct line and the provider stays', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('gw.example'));
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(prefs), { [ROADS]: DIRECT });
  assert.deepEqual(prefs.log.filter(([, name]) => DECLARED.includes(name)), []);
  assert.equal(prefs.user.get('network.trr.uri'), URI);
  assert.equal(prefs.user.get('network.trr.bootstrapAddr'), BOOTSTRAP);
});

test('a provider the core declared with other values is left as it is', () => {
  const { registry, prefs } = session();
  prefs.user.set('network.trr.uri', 'https://other.example/dns-query');
  prefs.user.set('network.trr.bootstrapAddr', '192.0.2.1');
  registry.setBrowserProxy(launch('gw.example'));
  assert.equal(prefs.user.get('network.trr.uri'), 'https://other.example/dns-query');
  assert.equal(prefs.user.get('network.trr.bootstrapAddr'), '192.0.2.1');
  assert.equal(prefs.user.get(ROADS), entry('*', { v6: true }));
});

test('DoH with no declared uri refuses the command, writes nothing, restores the proxy', () => {
  const { registry, prefs, newContext } = session({ declared: false });
  assert.throws(() => registry.setBrowserProxy(launch('gw.example')), /network\.trr\.uri/);
  assert.equal(registry._browserProxy, null);
  const context = newContext('ctx-1');
  assert.throws(() => context.setProxy(proxy('c.example')), /network\.trr\.uri/);
  assert.equal(context._proxy, null, 'a proxy with no DoH behind it would leak the names');
  assert.deepEqual(prefs.log, [], 'nothing is written before the refusal');
  assert.equal(prefs.user.has(ROADS), false);
});

test('an empty uri counts as no declaration, and no proxy needs none', () => {
  const { registry, prefs } = session({ declared: false });
  prefs.user.set('network.trr.uri', '');
  assert.throws(() => registry.setBrowserProxy(launch('gw.example')), /network\.trr\.uri/);
  registry.setNoBrowserProxy(roadOf());
  assert.deepEqual(trr(prefs), { [ROADS]: DIRECT });
});

test('TrrPrefs.js holds no provider: no constant, no address, no name', () => {
  const text = read('TrrPrefs.js');
  assert.doesNotMatch(text, /TRR_URI|TRR_BOOTSTRAP|162\.159|cloudflare/i);
  assert.doesNotMatch(text, /['"]network\.trr\.bootstrapAddr['"]/);
  // The only mention of the uri is the read of the core's declaration.
  assert.equal(text.match(/['"]network\.trr\.uri['"]/g).length, 1);
  assert.match(text, /getStringPref\('network\.trr\.uri', ''\)/);
  for (const file of ['TargetRegistry.js', 'SessionRoute.js', 'EarlyProxyHold.js', 'NetworkObserver.js',
    'protocol/BrowserHandler.js'])
    assert.doesNotMatch(read(file), /162\.159\.61\.4|cloudflare-dns/, file);
});

// What the core measures about the exit of a context's own proxy (`road.exit.v6`, Browser.setContextProxy) reaches the engine in the
// entry of the context in network.trr.stealth.roads: the contexts with a proxy of their own whose entry lacks the token `v6` are the
// ones whose exit does not have IPv6 (lackingOf).
test('a context whose exit has IPv6 is not in the list without IPv6; one that has none, or does not say, is', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const yes = newContext('yes');
  yes.setProxy(proxy('yes.example', { v6: true }));
  assert.equal(yes._proxy.road.exit.v6, V6, 'the record keeps what the core said');
  assert.equal(lackingOf(prefs, 'v6'), '', 'the only context has IPv6: the list is there and empty');
  assert.equal(proxiedOf(prefs), String(yes.userContextId), 'v6 does not change who is proxied');
  const no = newContext('no');
  no.setProxy(proxy('no.example', { v6: false }));
  assert.equal(lackingOf(prefs, 'v6'), String(no.userContextId));
  const silent = newContext('silent');
  silent.setProxy(proxy('silent.example'));
  assert.equal(silent._proxy.road.exit.v6, null);
  assert.equal(lackingOf(prefs, 'v6'), `${no.userContextId},${silent.userContextId}`, 'v6 absent is: no IPv6');
  const yes2 = newContext('yes2');
  yes2.setProxy(proxy('yes2.example', { v6: true }));
  assert.equal(lackingOf(prefs, 'v6'), `${no.userContextId},${silent.userContextId}`, 'a second context with IPv6 is not listed');
  assert.equal(proxiedOf(prefs), [yes, no, silent, yes2].map(c => c.userContextId).join(','), 'all four are proxied');
});

test('the list without IPv6 holds two contexts, ascending, and a context once', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const a = newContext('a');
  const b = newContext('b');
  b.setProxy(proxy('b.example', { v6: false }));
  a.setProxy(proxy('a.example', { v6: false }));
  assert.equal(lackingOf(prefs, 'v6'), `${a.userContextId},${b.userContextId}`);
  a.setProxy(proxy('a.example', { v6: false, port: 1081 }));
  assert.equal(lackingOf(prefs, 'v6'), `${a.userContextId},${b.userContextId}`, 'replaced: still once');
});

test('a context whose measure changes rewrites the list without IPv6, and only that list', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const context = newContext('ctx');
  context.setProxy(proxy('c.example', { v6: true }));
  assert.equal(lackingOf(prefs, 'v6'), '');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example', { v6: false }));
  assert.equal(context._proxy.road.exit.v6, null);
  assert.deepEqual(prefs.log, [['set', ROADS, `${DIRECT};${entry(context.userContextId)}`]], 'true to false: listed, nothing else written');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example', { v6: true }));
  assert.deepEqual(prefs.log, [['set', ROADS, `${DIRECT};${entry(context.userContextId, { v6: true })}`]], 'false to true: gone from the list, nothing else written');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example', { v6: true, port: 1081 }));
  assert.deepEqual(prefs.log, [], 'the same measure: silent');
  context.setProxy(proxy('c.example'));
  assert.equal(lackingOf(prefs, 'v6'), String(context.userContextId), 'a measure that is no longer said is: no IPv6');
});

test('the browser-wide proxy is never in the list without IPv6, and a context without a proxy of its own is not', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example', { v6: false }));
  newContext('plain');
  assert.equal(lackingOf(prefs, 'v6'), '', 'the exit of the launch is the declared network, read in C++');
  assert.equal(proxiedOf(prefs), '*');
  const own = newContext('own');
  own.setProxy(proxy('own.example'));
  assert.equal(lackingOf(prefs, 'v6'), String(own.userContextId));
  assert.equal(proxiedOf(prefs), `*,${own.userContextId}`);
});

test('a context that ended stays in the list without IPv6, or out of it, as its record said', async () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const yes = newContext('yes');
  yes.setProxy(proxy('yes.example', { v6: true }));
  const no = newContext('no');
  no.setProxy(proxy('no.example', { v6: false }));
  const plain = newContext('plain');
  await no.destroy();
  await yes.destroy();
  await plain.destroy();
  assert.equal(proxiedOf(prefs), `${yes.userContextId},${no.userContextId}`, 'both ended contexts are still proxied');
  assert.equal(lackingOf(prefs, 'v6'), String(no.userContextId),
      'its lookups in flight still know the family of its exit; the one with IPv6 is still not listed');
  const later = newContext('later');
  later.setProxy(proxy('later.example', { v6: true }));
  assert.equal(lackingOf(prefs, 'v6'), String(no.userContextId), 'a new context does not inherit an ended one');
});

test('the family of the exit is in the roads when they say a context is proxied, and the roads are the first written when DoH turns off', () => {
  const { registry, prefs, newContext } = session();
  // What the roads say of the families at the instant they are written with a proxied context.
  const seen = [];
  const set = prefs.setStringPref;
  prefs.setStringPref = (name, value) => {
    if (name === ROADS && proxied(value))
      seen.push([proxied(value), lacking(value, 'v6')]);
    set(name, value);
  };
  registry.setNoBrowserProxy(roadOf());
  const one = newContext('one');
  one.setProxy(proxy('one.example'));
  assert.deepEqual(seen, [[String(one.userContextId), String(one.userContextId)]],
      'the family of the context is known before the list says it is proxied');
  seen.length = 0;
  const two = newContext('two');
  two.setProxy(proxy('two.example', { v6: false }));
  assert.deepEqual(seen, [[`${one.userContextId},${two.userContextId}`, `${one.userContextId},${two.userContextId}`]]);
  assert.deepEqual(prefs.log.slice(-2).map(e => e[1]), ['network.trr.excluded-domains', ROADS]);
  // Turning off: the roads are written first, the names cleared after them.
  const { registry: other, prefs: otherPrefs } = session();
  other.setBrowserProxy(launch('gw.example'));
  otherPrefs.log.length = 0;
  other.setNoBrowserProxy(roadOf());
  assert.deepEqual(otherPrefs.log.map(e => e[1]), [ROADS, 'network.trr.excluded-domains']);
});

test('a write that throws puts the roads back, the families of the exits with them', () => {
  for (const target of [ROADS]) {
    const { registry, prefs, newContext } = session();
    registry.setNoBrowserProxy(roadOf());
    const a = newContext('a');
    a.setProxy(proxy('a.example', { v6: true }));
    const before = new Map(prefs.user);
    const b = newContext('b');
    const set = prefs.setStringPref;
    prefs.setStringPref = (name, value) => {
      if (name === target)
        throw new Error('NS_ERROR_FAILURE ' + name);
      set(name, value);
    };
    assert.throws(() => b.setProxy(proxy('b.example', { v6: false })), /NS_ERROR_FAILURE/, target);
    assert.equal(b._proxy, null);
    assert.equal(lackingOf(prefs, 'v6'), '', `${target}: the list without IPv6 is what the restored registry says`);
    assert.equal(proxiedOf(prefs), String(a.userContextId), target);
    assert.deepEqual([...prefs.user].sort(), [...before].sort(), target);
    // The very first proxy: nothing is left behind.
    const fresh = session();
    fresh.registry.setNoBrowserProxy(roadOf());
    const setFresh = fresh.prefs.setStringPref;
    fresh.prefs.setStringPref = (name, value) => {
      if (name === target)
        throw new Error('NS_ERROR_FAILURE ' + name);
      setFresh(name, value);
    };
    assert.throws(() => fresh.newContext('c').setProxy(proxy('c.example')), /NS_ERROR_FAILURE/, target);
    assert.deepEqual(trr(fresh.prefs), { [ROADS]: DIRECT }, `${target}: no entry of a proxy is left behind`);
  }
});

test('no entry of a proxy lacks IPv6 when the last proxy leaves, and none does for a launch proxy', () => {
  const { registry, prefs } = session();
  registry.setBrowserProxy(launch('gw.example'));
  assert.equal(prefs.user.has(ROADS), true);
  assert.equal(lackingOf(prefs, 'v6'), '');
  registry.setNoBrowserProxy(roadOf());
  assert.equal(prefs.user.get(ROADS), DIRECT);
  const fresh = session();
  fresh.registry.setNoBrowserProxy(roadOf());
  assert.equal(fresh.prefs.user.get(ROADS), DIRECT, 'no proxy ever: only the direct entry');
});

// The field travels from the protocol to the record of the context in the road of the command (`road.exit.v6`), and is named in one place:
// the Road type. No command names it on its own, and the handler passes the road on whole.
test('v6 is a field of the road of Browser.setContextProxy, passed on to the record of the context, and of nothing else', () => {
  const protocol = read('protocol/Protocol.js');
  const between = (text, from, to) => text.slice(text.indexOf(from), text.indexOf(to, text.indexOf(from)));
  assert.match(between(protocol, "'setContextProxy': {", "'setHTTPCredentials': {"), /\broad: browserTypes\.Road\b/);
  assert.doesNotMatch(between(protocol, "'setBrowserProxy': {", "'setHTTPCredentials': {"), /\bv6\b/);
  assert.equal((protocol.match(/\bv6: t\.Nullable\(t\.String\)/g) || []).length, 1);
  const handler = read('protocol/BrowserHandler.js');
  assert.match(handler, /\['Browser\.setContextProxy'\]\(\{[^}]*\broad\b[^}]*\}\)[\s\S]*?setProxy\(\{[^}]*\broad\b[^}]*\}\)/);
  assert.doesNotMatch(handler, /\bv6\b/);
  assert.equal(read('TrrPrefs.js').match(/'network\.trr\.stealth\.roads'/g).length, 1, 'the name is written once');
});

test('the registry calls the one function at each event, before the hold lifts', () => {
  const text = read('TargetRegistry.js');
  assert.match(text, /importESModule\('resource:\/\/gre\/modules\/juggler\/SessionRoute\.js'\)/);
  const between = (from, to) => text.slice(text.indexOf(from), text.indexOf(to, text.indexOf(from)));
  for (const [from, to] of [
    ['  setBrowserProxy(proxy) {', '  setNoBrowserProxy(road) {'],
    ['  setNoBrowserProxy(road) {', '  _decideRoad(proxy, road, doh) {'],
  ])
    assert.ok(between(from, to).indexOf('this._decideRoad(') > 0, from);
  const decideRoad = between('  _decideRoad(proxy, road, doh) {', '  // Whether the proxy of the default context');
  assert.ok(decideRoad.indexOf('this._deriveRoad()') > 0);
  assert.ok(decideRoad.indexOf('this._deriveRoad()') < decideRoad.indexOf('this._decideBrowserProxy()'));
  const contextProxy = between('  setProxy(proxy) {', '  setIgnoreHTTPSErrors(');
  assert.match(contextProxy, /this\._registry\._deriveRoad\(\)/);
  const destroy = between('  async destroy() {', '  async setServiceWorkersBlocked(');
  assert.ok(destroy.indexOf('_userContextIdToBrowserContext.delete') < destroy.indexOf('this._registry._deriveRoad()'));
  // One function recomputes the state; nothing else in the Juggler writes a TRR pref.
  for (const file of ['SessionRoute.js', 'EarlyProxyHold.js', 'NetworkObserver.js', 'protocol/BrowserHandler.js'])
    assert.doesNotMatch(read(file), /network\.trr\./, file);
});

test('TrrPrefs.js is installed with the other modules', () => {
  assert.match(read('moz.build'), /"StealthCursor\.js",\n\s+"StealthFirstPage\.sys\.mjs",\n\s+"StrokeBirth\.js",\n\s+"TargetRegistry\.js",\n\s+"Trace\.js",\n\s+"TrrPrefs\.js",\n\]/);
});

// localhost and local resolve natively on purpose, as a retail Firefox does, in
// addition to the proxy names in network.trr.excluded-domains: the engine keeps
// Mozilla's built-in exclusions and neither writes nor clears them.
test("the built-in exclusions of retail stay: 'localhost,local', untouched by TrrPrefs.js", () => {
  const text = read('TrrPrefs.js');
  assert.doesNotMatch(text, /builtin-excluded-domains/);
  const tree = path.join(ROOT, '..');
  const lines = execFileSync('git', ['grep', '-n', 'network.trr.builtin-excluded-domains', '--', 'modules/libpref/init/all.js'],
      { cwd: tree, encoding: 'utf8' }).trim().split(/\r?\n/);
  assert.equal(lines.length, 1, 'declared once');
  assert.match(lines[0], /pref\("network\.trr\.builtin-excluded-domains", "localhost,local"\);/);
});

// What the core measures about the IPv4 of the exit of a context's own proxy (`road.exit.v4`, Browser.setContextProxy) reaches the engine
// in the entry of the context in network.trr.stealth.roads: the entries that lack the token `v4` are the exits without IPv4 (lackingOf).
// A road has at least one family (Juggler refuses the road of an exit with neither), so a context without IPv4 says `v6: true` here.
test('a context whose exit says v4 false is in the list without IPv4; one that has IPv4, or does not say, is not', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const silent = newContext('silent');
  silent.setProxy(proxy('silent.example'));
  assert.equal(silent._proxy.road.exit.v4, true);
  assert.equal(lackingOf(prefs, 'v4'), '', 'v4 absent is: IPv4 (the list is there and empty)');
  const yes = newContext('yes');
  yes.setProxy(proxy('yes.example', { v4: true }));
  assert.equal(yes._proxy.road.exit.v4, true, 'the record keeps what the core said');
  assert.equal(lackingOf(prefs, 'v4'), '');
  const no = newContext('no');
  no.setProxy(proxy('no.example', { v4: false, v6: true }));
  assert.equal(no._proxy.road.exit.v4, false);
  assert.equal(lackingOf(prefs, 'v4'), String(no.userContextId));
  assert.equal(proxiedOf(prefs), [silent, yes, no].map(c => c.userContextId).join(','), 'v4 does not change who is proxied');
  assert.equal(lackingOf(prefs, 'v6'), [silent, yes].map(c => c.userContextId).join(','), 'and says nothing about IPv6: the one without IPv4 has it, the road needs a family');
  const no2 = newContext('no2');
  no2.setProxy(proxy('no2.example', { v4: false, v6: true }));
  assert.equal(lackingOf(prefs, 'v4'), `${no.userContextId},${no2.userContextId}`, 'ascending, once each');
  assert.equal(lackingOf(prefs, 'v6'), [silent, yes].map(c => c.userContextId).join(','), 'v6 true is out of the list without IPv6');
});

test('a context whose measure of IPv4 changes rewrites the list without IPv4, and only that list', () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const context = newContext('ctx');
  context.setProxy(proxy('c.example'));
  assert.equal(lackingOf(prefs, 'v4'), '');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example', { v4: false, v6: true }));
  assert.deepEqual(prefs.log, [['set', ROADS, `${DIRECT};${entry(context.userContextId, { v4: false, v6: true })}`]], 'v4 false: listed, nothing else written');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example', { v4: true }));
  assert.deepEqual(prefs.log, [['set', ROADS, `${DIRECT};${entry(context.userContextId)}`]], 'v4 true: gone from the list, nothing else written');
  prefs.log.length = 0;
  context.setProxy(proxy('c.example'));
  assert.deepEqual(prefs.log, [], 'a measure that is no longer said is IPv4: silent');
});

test('the browser-wide proxy is never in the list without IPv4, and a context without a proxy of its own is not', () => {
  const { registry, prefs, newContext } = session();
  registry.setBrowserProxy(launch('gw.example', { v4: false }));
  newContext('plain');
  assert.equal(lackingOf(prefs, 'v4'), '', 'the exit of the launch is the declared network, read in C++');
  const own = newContext('own');
  own.setProxy(proxy('own.example', { v4: false, v6: true }));
  assert.equal(lackingOf(prefs, 'v4'), String(own.userContextId));
});

test('a context that ended stays in the list without IPv4, or out of it, as its record said', async () => {
  const { registry, prefs, newContext } = session();
  registry.setNoBrowserProxy(roadOf());
  const yes = newContext('yes');
  yes.setProxy(proxy('yes.example', { v4: true }));
  const silent = newContext('silent');
  silent.setProxy(proxy('silent.example'));
  const no = newContext('no');
  no.setProxy(proxy('no.example', { v4: false, v6: true }));
  await no.destroy();
  await yes.destroy();
  await silent.destroy();
  assert.equal(lackingOf(prefs, 'v4'), String(no.userContextId), 'its lookups in flight still know the family of its exit');
  const later = newContext('later');
  later.setProxy(proxy('later.example', { v4: true }));
  assert.equal(lackingOf(prefs, 'v4'), String(no.userContextId), 'a new context does not inherit an ended one');
});

test('the family of the exit is in the roads when they say a context is proxied, and no entry of a proxy lacks IPv4 when the last proxy leaves', () => {
  const { registry, prefs, newContext } = session();
  const seen = [];
  const set = prefs.setStringPref;
  prefs.setStringPref = (name, value) => {
    if (name === ROADS && proxied(value))
      seen.push([proxied(value), lacking(value, 'v4')]);
    set(name, value);
  };
  registry.setNoBrowserProxy(roadOf());
  const one = newContext('one');
  one.setProxy(proxy('one.example', { v4: false, v6: true }));
  assert.deepEqual(seen, [[String(one.userContextId), String(one.userContextId)]],
      'the family of the context is known before the list says it is proxied');
  const { registry: other, prefs: otherPrefs } = session();
  other.setBrowserProxy(launch('gw.example'));
  assert.equal(lacking(otherPrefs.user.get(ROADS), 'v4'), '', 'written empty for a launch proxy');
  other.setNoBrowserProxy(roadOf());
  assert.equal(otherPrefs.user.get(ROADS), DIRECT, 'cleared with the others');
  const fresh = session();
  fresh.registry.setNoBrowserProxy(roadOf());
  assert.equal(fresh.prefs.user.get(ROADS), DIRECT, 'no proxy ever: only the direct entry');
});

test('a write that throws puts the roads back, the IPv4 of the exits with them', () => {
  for (const target of [ROADS]) {
    const { registry, prefs, newContext } = session();
    registry.setNoBrowserProxy(roadOf());
    const a = newContext('a');
    a.setProxy(proxy('a.example', { v4: true }));
    const before = new Map(prefs.user);
    const b = newContext('b');
    const set = prefs.setStringPref;
    prefs.setStringPref = (name, value) => {
      if (name === target)
        throw new Error('NS_ERROR_FAILURE ' + name);
      set(name, value);
    };
    assert.throws(() => b.setProxy(proxy('b.example', { v4: false, v6: true })), /NS_ERROR_FAILURE/, target);
    assert.equal(b._proxy, null);
    assert.equal(lackingOf(prefs, 'v4'), '', `${target}: the list without IPv4 is what the restored registry says`);
    assert.deepEqual([...prefs.user].sort(), [...before].sort(), target);
  }
});

// The field travels from the protocol to the record of the context in the road of the command (`road.exit.v4`), and is named in one place:
// the Road type. No command names it on its own, and the handler passes the road on whole.
test('v4 is a field of the road of Browser.setContextProxy, passed on to the record of the context, and of nothing else', () => {
  const protocol = read('protocol/Protocol.js');
  const between = (text, from, to) => text.slice(text.indexOf(from), text.indexOf(to, text.indexOf(from)));
  assert.match(between(protocol, "'setContextProxy': {", "'setHTTPCredentials': {"), /\broad: browserTypes\.Road\b/);
  assert.doesNotMatch(between(protocol, "'setBrowserProxy': {", "'setHTTPCredentials': {"), /\bv4\b/);
  assert.equal((protocol.match(/\bv4: t\.Boolean\b/g) || []).length, 1);
  const handler = read('protocol/BrowserHandler.js');
  assert.match(handler, /\['Browser\.setContextProxy'\]\(\{[^}]*\broad\b[^}]*\}\)[\s\S]*?setProxy\(\{[^}]*\broad\b[^}]*\}\)/);
  assert.doesNotMatch(handler, /\bv4\b/);
  assert.equal(read('TrrPrefs.js').match(/'network\.trr\.stealth\.roads'/g).length, 1, 'the name is written once');
});
