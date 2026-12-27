// The request for the DoH server of a session behind a SOCKS proxy goes by NAME where the road of the proxy says so, and the channel
// filter hands each channel the proxy info that matches.
//
// Behind a SOCKS proxy necko resolves the name of the DoH server itself (bootstrapAddr gives an IPv4 literal) and asks the proxy for that
// literal; an exit without IPv4, or a proxy that refuses addresses, cannot take it, and the DoH of the session is dead. So a record has
// TWO proxy infos (SessionRoute.newProxyInfoFor): the one of the pages and the one of the DoH service channel, and the second has
// TRANSPARENT_PROXY_RESOLVES_HOST where the engine says the name of the DoH server goes to the proxy
// (nsIJugglerExitReflex.nameGoesToTheProxy(entry, true)). Which channel is the DoH service channel is the channel's own fact
// (nsIHttpChannelInternal.isTRRServiceChannel): the filter reads no pref and names no server, and the engine is asked ONCE per record,
// when the proxy is set, never per request.
//
// The real NetworkObserver, TargetRegistry, BrowserContext and SessionRoute run here on stubs, with a model of the engine that applies
// ITS rule (_exit_reflex.mjs: StealthNameGoesToTheProxy, netwerk/base/StealthRoute.cpp:216-289) to the entry of the record that
// the real TrrPrefs.js writes (roadEntry).
//
// Cases of the file before the rewrite (the DoH request was asked of the engine per channel, with its host and context, and SOCKS4 got
// the flag too) and where each one went:
//   - a request that is not for the DoH server, exit without IPv4 -> 'a channel that is not the DoH service channel ...';
//   - the DoH request of an exit with IPv4, or not saying -> 'the DoH service channel of a road that accepts addresses on an exit with IPv4 ...';
//   - the DoH request of an exit with no IPv4 gets the flag -> 'the DoH service channel of a road that accepts addresses on an exit without IPv4 ...'
//     (CHANGED for SOCKS4: never a name, StaticPrefList.yaml:16027-16030 and StealthRoute.cpp:260; see the table of the commit);
//   - the other flags of a SOCKS5 with coherent UDP stay -> 'the other flags of a SOCKS5 proxy with coherent UDP stay beside the one more';
//   - two requests get the same object, built once -> 'the two proxy infos of a record are built when the proxy is set ...';
//   - an http or https proxy is never asked, never has the flag -> 'an http or https proxy is never asked ...';
//   - the browser-wide proxy and a request with no context -> 'the browser-wide proxy ...';
//   - the proxy of the context the engine decides on -> 'the DoH service channel gets from the filter the proxy info of the record of its own context ...'
//     (the engine no longer decides the context: the record of the context does, and the engine answered for the record when it was set);
//   - a service that is missing, or throws, leaves the answer as it was -> 'an engine that cannot answer refuses the command ...'
//     (CHANGED: a record whose flag is not known is refused when it is set, so nothing is guessed; the request never goes direct either);
//   - the request is recognised by the engine alone -> 'the filter names no server ...'.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { CONTRACT, exitReflexService, giveTheEngine, loadTrrPrefs, nameGoesToTheProxy } from './_exit_reflex.mjs';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(ROOT, rel), 'utf8');

// A name the file does not define is undefined, so a test that needs it fails on its own assertion, not on a ReferenceError.
function load(file, scope, names) {
  const source = read(file).replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.map(n => `${n}: typeof ${n} === 'undefined' ? undefined : ${n}`).join(', ')} };`, scope);
  return scope.__names;
}

// The constants of nsIProxyInfo, read from the IDL itself: the test follows the number Mozilla gives, not a copy of it.
const idl = fs.readFileSync(path.join(ROOT, '..', 'netwerk/base/nsIProxyInfo.idl'), 'utf8');
function constant(name) {
  const m = idl.match(new RegExp(`const\\s+unsigned\\s+(?:short|long)\\s+${name}\\s*=\\s*([^;]+);`));
  assert.ok(m, `${name} is declared in nsIProxyInfo.idl`);
  const shift = m[1].trim().match(/^1\s*<<\s*(\d+)$/);
  return shift ? 1 << Number(shift[1]) : Number(m[1].trim());
}
const RESOLVES_HOST = constant('TRANSPARENT_PROXY_RESOLVES_HOST');
const nsIProxyInfo = {
  TRANSPARENT_PROXY_RESOLVES_HOST: RESOLVES_HOST,
  ALWAYS_TUNNEL_VIA_PROXY: constant('ALWAYS_TUNNEL_VIA_PROXY'),
  CARRIES_COHERENT_UDP: constant('CARRIES_COHERENT_UDP'),
};

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005 };
class HttpChannelInternal {}
const Ci = {
  nsIProtocolProxyChannelFilter: {},
  nsIJugglerExitReflex: { name: 'nsIJugglerExitReflex' },
  nsIHttpChannelInternal: HttpChannelInternal,
  nsIProxyInfo,
  nsITransportSecurityInfo: { TLS_VERSION_1: 1, TLS_VERSION_1_1: 2, TLS_VERSION_1_2: 3, TLS_VERSION_1_3: 4 },
};
const DOH_HOST = 'doh.example';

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

const { roadEntry } = loadTrrPrefs();

// The road of a command, as the commands carry it: the forms all accepted unless `forms` says otherwise; the exit has IPv4 unless `v4` is
// false and IPv6 only when `v6` is true, or when it has no IPv4 (a road has a family: Juggler refuses one with none); `udp` 'coherent' is
// `whole`, anything else is `none`.
const roadOf = ({ v4, v6, udp, forms } = {}) => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted', ...forms },
  exit: { v4: v4 !== false, v6: v6 === true || v4 === false ? '2001:db8::1' : null, udp: udp === 'coherent' ? 'whole' : 'none' },
});
const withRoad = (record, extra) => {
  const { v4, v6, udp, forms, ...rest } = extra;
  return { ...record, road: roadOf({ v4, v6, udp, forms }), ...rest };
};
const socks = (host, extra = {}) => withRoad({ type: 'socks', host, port: 1080, bypass: [], username: 'u', password: 'p' }, { udp: 'coherent', ...extra });
const socks4 = (host, extra = {}) => withRoad({ type: 'socks4', host, port: 1080, bypass: [] }, extra);
const http = (host, extra = {}) => withRoad({ type: 'http', host, port: 3128, bypass: [] }, extra);
// The forms of a proxy the core measured to refuse addresses: the engine sends it the name, as the retail does.
const NAMES_ONLY = { name: 'accepted', address: 'refused', port_80: 'accepted' };

// The session: the real SessionRoute on a proxy service that records every proxy info it builds, the real TargetRegistry with the
// service of the engine (`engine` says what it answers: the table of the engine, or a service that is missing or throws), and the real
// NetworkObserver, registered on it.
function session({ engine = 'present' } = {}) {
  const built = [];
  const service = exitReflexService({
    answer: (entry, theDoHServer) => {
      if (engine === 'throws')
        throw new Error('NS_ERROR_INVALID_ARG');
      return nameGoesToTheProxy(entry, theDoHServer);
    },
  });
  // The other methods of the service, as TargetRegistry asks them at a command.
  Object.assign(service, {
    declareLaunchUdpRoad() { return Promise.resolve(true); },
    declareContextUdpRoad() { return Promise.resolve(true); },
    warmTheDoHOfAContext() {},
    confirmTheDoHOfAContext() { return Promise.resolve(true); },
  });
  const routeScope = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { const info = { args }; built.push(info); return info; },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => ({ init() {}, update() {}, finish: () => '' }) },
    },
    Ci: { nsIProxyInfo, nsIHttpChannelInternal: HttpChannelInternal, nsICryptoHash: { SHA256: 3 }, nsIInterfaceRequestor: {}, nsIAuthPrompt2: {}, nsICancelable: {} },
    ChromeUtils: { generateQI: () => ({}) },
  };
  giveTheEngine(routeScope, { service, missing: engine === 'missing' });
  const route = load('SessionRoute.js', routeScope, ['newProxyInfoFor', 'proxyInfoForChannel', 'proxyForHost', 'deriveRoad']);
  let registry = null;
  let nextUserContextId = 20;
  const modules = {
    Helper,
    newProxyInfoFor: route.newProxyInfoFor,
    proxyInfoForChannel: route.proxyInfoForChannel,
    proxyForHost: route.proxyForHost,
    deriveRoad() {},
    GoneContexts: load('GoneContexts.js', {}, ['GoneContexts']).GoneContexts,
    ContextualIdentityService: { create: () => ({ userContextId: nextUserContextId++ }), remove() {}, getPublicIdentities: () => [] },
    ChannelEventSinkFactory: { getService: () => ({ registerCollector() {} }) },
    NetUtil: {},
    say() {},
    sayWhenHeldTooLong: () => {},
  };
  const reported = [];
  const { TargetRegistry, BrowserContext } = load('TargetRegistry.js', {
    Ci, Components: { results: Cr, utils: { reportError: e => reported.push(e) } },
    Cc: engine === 'missing' ? {} : { [CONTRACT]: { getService: iface => { assert.equal(iface, Ci.nsIJugglerExitReflex); return service; } } },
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
  registry = Object.create(TargetRegistry.prototype);
  registry._browserProxy = null;
  registry._browserRoad = null;
  registry._browserProxyDecided = false;
  registry._browserProxyListeners = [];
  registry._proxiesWithClashingAuthCacheKeys = new Set();
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  let filter = null;
  const { NetworkObserver } = load('NetworkObserver.js', {
    Components: { classes: { '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
      registerChannelFilter: f => { filter = f; },
    }) } }, interfaces: Ci, utils: {}, results: Cr, manager: {},
                  Constructor: () => function () {} },
    ChromeUtils: { importESModule: () => modules, generateQI: () => () => {} },
    Services: { obs: { addObserver() {}, notifyObservers() {} } },
    dump: () => {},
  }, ['NetworkObserver']);
  new NetworkObserver(registry);
  registry.setNoBrowserProxy(roadOf());
  const newContext = (proxy) => {
    const context = new BrowserContext(registry, 'ctx-' + nextUserContextId, false);
    if (proxy)
      context.setProxy(proxy);
    return context;
  };
  // What the filter answers a channel of a request of a context. A `kind` of channel: 'doh' is the DoH service channel (an HTTP channel
  // of the engine whose isTRRServiceChannel is true), 'page' any other HTTP channel, 'other' a channel that is no HTTP channel at all
  // (even one that carries the property: it is not asked about).
  const DEFAULT = { default: true };
  const answer = (host, context, kind = 'page') => {
    const answers = [];
    const channel = kind === 'other' ? {} : new HttpChannelInternal();
    Object.assign(channel, { URI: { host }, loadInfo: context === undefined ? null : { originAttributes: { userContextId: context.userContextId } } });
    if (kind === 'doh' || kind === 'other')
      channel.isTRRServiceChannel = true;
    else
      channel.isTRRServiceChannel = false;
    filter.applyFilter(channel, DEFAULT, { onProxyFilterResult: info => answers.push(info) });
    assert.equal(answers.length, 1, `${host}: answered once`);
    return answers[0];
  };
  // The default context (id 0), as the registry's constructor makes it.
  const defaultContext = () => new BrowserContext(registry, undefined, false);
  built.length = 0;
  service.asked.length = 0;
  return { registry, newContext, defaultContext, answer, built, service, reported, route, DEFAULT };
}

const flagsOf = info => info.args[7];
const hasFlag = info => (flagsOf(info) & RESOLVES_HOST) !== 0;
// What the engine says for the record, for the pages (false) and the DoH service channel (true): the table of the engine on the entry that
// roadEntry writes for the record, which is the very text the roads pref carries.
const engineSays = (record, theDoHServer) => nameGoesToTheProxy(roadEntry(record, record.road), theDoHServer);

test('a channel that is not the DoH service channel gets the proxy info of the pages: no flag where the road accepts addresses, whatever the family of the exit', () => {
  const { newContext, answer, route } = session();
  const record = socks('gw.example', { v4: false });
  const context = newContext(record);
  const info = answer('page.example', context);
  assert.equal(hasFlag(info), false);
  assert.equal(info, route.newProxyInfoFor(record), 'the proxy info of the pages, the very object');
  assert.notEqual(info, route.newProxyInfoFor(record, true), 'not the one of the DoH service channel');
});

test('the DoH service channel of a road that accepts addresses on an exit with IPv4, or that does not say, gets a proxy info without the flag', () => {
  const { newContext, answer, route } = session();
  for (const extra of [{ v4: true }, {}]) {
    const record = socks('gw.example', extra);
    const context = newContext(record);
    const info = answer(DOH_HOST, context, 'doh');
    assert.equal(hasFlag(info), false, JSON.stringify(extra));
    assert.equal(info, route.newProxyInfoFor(record, true), `${JSON.stringify(extra)}: the proxy info of the DoH service channel`);
  }
});

test('the DoH service channel of a road that accepts addresses on an exit without IPv4 gets the same proxy info with the one flag more; SOCKS4 never does', () => {
  const { newContext, answer, route, service } = session();
  const record = socks('gw.example', { v4: false });
  const context = newContext(record);
  const plain = route.newProxyInfoFor(record);
  const info = answer(DOH_HOST, context, 'doh');
  assert.ok(service.asked.some(([entry, forTheDoHServer]) => entry === roadEntry(record, record.road) && forTheDoHServer === true),
      'the engine was asked for the entry of the record, for the DoH server');
  assert.equal(hasFlag(info), true, 'socks: the flag');
  assert.notEqual(info, plain);
  assert.deepEqual(info.args.slice(0, 7), plain.args.slice(0, 7), 'endpoint, credentials, header, isolation key');
  assert.equal(flagsOf(info), flagsOf(plain) | RESOLVES_HOST, 'the other flags are the same');
  assert.deepEqual(info.args.slice(8), plain.args.slice(8), 'failover timeout and proxy');
  assert.equal(hasFlag(plain), false, 'the pages\' proxy info has none on a road that accepts addresses');
  // SOCKS4 sends the IPv4 address and nothing else, whatever the road says (network.proxy.socks_remote_dns is false,
  // StaticPrefList.yaml:16027-16030): the DoH service channel of a SOCKS4 record has no flag either.
  const record4 = socks4('gw4.example', { v4: false });
  const context4 = newContext(record4);
  const info4 = answer(DOH_HOST, context4, 'doh');
  assert.equal(hasFlag(info4), false, 'socks4: never a name');
  assert.equal(info4, route.newProxyInfoFor(record4, true));
  // Negative control: the rule of the filter before this commit (the DoH request of a context whose exit has no IPv4 got the flag, for
  // SOCKS and SOCKS4 alike) would have flagged this one; the table of the engine does not, so this assertion tells the two rules apart.
  const oldRuleFlags = record => record.road.exit.v4 === false;
  assert.equal(oldRuleFlags(record4), true);
  assert.notEqual(oldRuleFlags(record4), hasFlag(info4));
});

test('the other flags of a SOCKS5 proxy with coherent UDP stay beside the one more', () => {
  const { newContext, answer } = session();
  const context = newContext(socks('gw.example', { v4: false, udp: 'coherent' }));
  assert.equal(flagsOf(answer(DOH_HOST, context, 'doh')), nsIProxyInfo.CARRIES_COHERENT_UDP | RESOLVES_HOST);
  assert.equal(flagsOf(answer('page.example', context)), nsIProxyInfo.CARRIES_COHERENT_UDP);
});

test('the two proxy infos of a record are built when the proxy is set, each once, and the filter builds nothing', () => {
  const { newContext, answer, built, route, service } = session();
  const record = socks('gw.example', { v4: false });
  const context = newContext(record);
  assert.equal(built.length, 1, 'the proxy info of the pages is built by the command that sets the proxy');
  // deriveRoad is a stub in this world (the real one is run by the_flag_of_each_proxy_info_comes_from_the_engines_answer.test.mjs, which
  // proves it builds both for every record it accepts): here its second build is made by hand.
  const doh = route.newProxyInfoFor(record, true);
  assert.equal(built.length, 2);
  built.length = 0;
  service.asked.length = 0;
  const first = answer(DOH_HOST, context, 'doh');
  const second = answer(DOH_HOST, context, 'doh');
  const third = answer(DOH_HOST, context, 'doh');
  assert.equal(first, doh);
  assert.equal(second, first);
  assert.equal(third, first);
  assert.equal(answer('page.example', context), route.newProxyInfoFor(record));
  assert.deepEqual(built, [], 'no proxy info built while a channel is answered');
  assert.deepEqual(service.asked, [], 'and the engine is not asked per request');
});

test('an http or https proxy is never asked of the engine and never has the flag: there the CONNECT names the origin', () => {
  const { newContext, answer, service, route } = session();
  for (const type of ['http', 'https']) {
    const record = { ...http('gw.example', { v4: false }), type };
    const context = newContext(record);
    service.asked.length = 0;
    for (const kind of ['doh', 'page']) {
      const info = answer(DOH_HOST, context, kind);
      assert.equal(hasFlag(info), false, `${type} ${kind}`);
      assert.equal(info, route.newProxyInfoFor(record, kind === 'doh'), `${type} ${kind}`);
    }
    route.newProxyInfoFor(record, true);
    assert.deepEqual(service.asked, [], `${type}: the engine is not asked`);
  }
});

test('the browser-wide proxy, and a request with no loadInfo: the proxy info of the record of the launch, with the flag by its road', () => {
  for (const [label, extra, expectFlag] of [
    ['an exit with IPv4 that accepts addresses', {}, false],
    ['an exit without IPv4 that accepts addresses', { v4: false }, true],
    ['an exit with IPv4 that refuses addresses', { forms: NAMES_ONLY }, true],
  ]) {
    const { registry, answer, route } = session();
    const record = socks('gw.example', extra);
    registry.setBrowserProxy(record);
    const info = answer(DOH_HOST, undefined, 'doh');
    assert.equal(hasFlag(info), expectFlag, label);
    assert.equal(hasFlag(info), engineSays(record, true), `${label}: what the engine says`);
    assert.equal(info, route.newProxyInfoFor(record, true), `${label}: the proxy of the browser, the DoH info`);
    assert.equal(info.args[1], 'gw.example', 'the proxy of the browser');
    assert.equal(hasFlag(answer('page.example', undefined)), engineSays(record, false), `${label}: the pages' proxy info`);
  }
});

test('a channel that is no HTTP channel gets the proxy info of the pages even if it carries the property of the DoH service channel; an HTTP channel that is not one too', () => {
  const { newContext, answer, route } = session();
  const record = socks('gw.example', { v4: false });
  const context = newContext(record);
  assert.equal(answer(DOH_HOST, context, 'doh'), route.newProxyInfoFor(record, true));
  assert.equal(answer(DOH_HOST, context, 'page'), route.newProxyInfoFor(record), 'an HTTP channel of the pages, even for the name of the DoH server');
  assert.equal(answer(DOH_HOST, context, 'other'), route.newProxyInfoFor(record), 'not an HTTP channel of the engine: asked nothing');
});

test('on a road that sends the name to the proxy, the pages\' proxy info has the flag too: the name is resolved by the proxy, as the retail does', () => {
  const { newContext, answer, route } = session();
  for (const forms of [NAMES_ONLY, { name: 'unmeasured', address: 'unmeasured', port_80: 'unmeasured' }]) {
    const record = socks('gw.example', { forms });
    const context = newContext(record);
    assert.equal(hasFlag(answer('page.example', context)), true, JSON.stringify(forms));
    assert.equal(hasFlag(answer(DOH_HOST, context, 'doh')), true, JSON.stringify(forms));
    assert.equal(answer('page.example', context), route.newProxyInfoFor(record));
  }
  // SOCKS4 never, on any road.
  const record4 = socks4('gw4.example', { forms: NAMES_ONLY });
  const context4 = newContext(record4);
  assert.equal(hasFlag(answer('page.example', context4)), false);
  assert.equal(hasFlag(answer(DOH_HOST, context4, 'doh')), false);
});

// The proxy the filter answers is the one of the record of the context the channel is of (a context's own, else the browser's), and the flag
// is the engine's answer for that very record: one record per request, read by the filter from the registry (proxyFor, userContextIdOf).
const hostOf = info => info.args[1];
function assertTheFilterGave(label, { route }, info, record, theDoHServer) {
  assert.ok(record, `${label}: the context has a proxy to leave by`);
  assert.equal(hostOf(info), record.host, `${label}: the filter gave ${hostOf(info)}, the proxy of the context is ${record.host}`);
  assert.equal(info, route.newProxyInfoFor(record, theDoHServer), `${label}: the very proxy info of the record`);
  assert.equal(hasFlag(info), engineSays(record, theDoHServer), `${label}: the flag is what the engine says for the record`);
}

test('the DoH service channel gets from the filter the proxy info of the record of its own context, the launch\'s included', async () => {
  // 1. a context with a proxy of its own whose exit has no IPv4 (the launch has a proxy too, another one).
  {
    const s = session();
    s.registry.setBrowserProxy(socks('launch.example'));
    const record = socks('ctx.example', { v4: false });
    const context = s.newContext(record);
    const info = s.answer(DOH_HOST, context, 'doh');
    assertTheFilterGave('1 own proxy, no IPv4', s, info, record, true);
    assert.equal(hasFlag(info), true, '1: the flag');
  }
  // 2. a context with a proxy of its own whose exit has IPv4, the exit of the launch has none.
  {
    const s = session();
    s.registry.setBrowserProxy(socks('launch.example', { v4: false }));
    const record = socks('ctx.example', { v4: true });
    const context = s.newContext(record);
    const info = s.answer(DOH_HOST, context, 'doh');
    assertTheFilterGave('2 own proxy, IPv4', s, info, record, true);
    assert.equal(hasFlag(info), false, '2: no flag, whatever the launch has');
  }
  // 3 and 4. a context with no proxy of its own takes the proxy of the browser, and its road decides.
  for (const launchHasIPv4 of [false, true]) {
    const s = session();
    const launch = socks('launch.example', { v4: launchHasIPv4 });
    s.registry.setBrowserProxy(launch);
    const context = s.newContext(null);
    const info = s.answer(DOH_HOST, context, 'doh');
    assertTheFilterGave(`${launchHasIPv4 ? 4 : 3} no proxy of its own, the launch has${launchHasIPv4 ? '' : ' no'} IPv4`, s, info, launch, true);
    assert.equal(hostOf(info), 'launch.example');
    assert.equal(hasFlag(info), !launchHasIPv4, `${launchHasIPv4 ? 4 : 3}: the road of the launch decides`);
  }
  // 5, 6 and 5b. the default context (id 0) with a proxy of its own beside the one of the browser: a channel with no loadInfo, and
  // one with a loadInfo of context 0, are both context 0.
  for (const [label, own, loadInfo] of [
    ['5 default context, own proxy with IPv4, channel with no loadInfo', { v4: true }, false],
    ['5b default context, own proxy without IPv4, channel with no loadInfo', { v4: false }, false],
    ['6 default context, own proxy with IPv4, channel with loadInfo of context 0', { v4: true }, true],
    ['6b default context, own proxy without IPv4, channel with loadInfo of context 0', { v4: false }, true],
  ]) {
    const s = session();
    s.registry.setBrowserProxy(socks('launch.example', { v4: false }));
    const context = s.defaultContext();
    const record = socks('ctx.example', own);
    context.setProxy(record);
    assert.equal(context.userContextId, 0);
    const info = s.answer(DOH_HOST, loadInfo ? context : undefined, 'doh');
    assertTheFilterGave(label, s, info, record, true);
    assert.equal(hostOf(info), 'ctx.example', `${label}: the proxy of context 0 is the one the request leaves by`);
    assert.equal(hasFlag(info), own.v4 === false, `${label}: the road of context 0 decides`);
  }
  // 7. a context that ended with a proxy of its own whose exit has no IPv4: its request in flight still has its proxy and its road.
  {
    const s = session();
    s.registry.setBrowserProxy(socks('launch.example'));
    const record = socks('ctx.example', { v4: false });
    const context = s.newContext(record);
    const id = context.userContextId;
    await context.destroy();
    assert.equal(s.registry.browserContextForUserContextId(id), undefined, '7: the context left the registry');
    const info = s.answer(DOH_HOST, { userContextId: id }, 'doh');
    assertTheFilterGave('7 a context that ended', s, info, record, true);
    assert.equal(hasFlag(info), true, '7: the flag');
  }
});

test('an engine that cannot answer refuses the command of a SOCKS record, and nothing is stored; an http record needs no answer', () => {
  for (const engine of ['missing', 'throws']) {
    const { newContext, registry, answer, DEFAULT } = session({ engine });
    const context = newContext(null);
    assert.throws(() => context.setProxy(socks('gw.example', { v4: false })), engine === 'missing' ? /nsIJugglerExitReflex is not there/ : /NS_ERROR_INVALID_ARG/, engine);
    assert.equal(context._proxy ?? null, null, `${engine}: the context has no proxy`);
    assert.equal(answer(DOH_HOST, context, 'doh'), DEFAULT, `${engine}: no record, the default road, and the client was told`);
    assert.throws(() => registry.setBrowserProxy(socks4('gw.example')), () => true, `${engine}: SOCKS4 is asked too`);
    assert.equal(registry._browserProxy, null, `${engine}: no browser proxy stored`);
    // An http record never asks the engine.
    const withHttp = newContext(http('gw.example'));
    assert.equal(hasFlag(answer(DOH_HOST, withHttp, 'doh')), false, engine);
  }
});

test('the filter names no server and reads no pref: the channel says whether it is the DoH service channel, and the engine was asked when the proxy was set', () => {
  const registry = read('TargetRegistry.js');
  assert.doesNotMatch(registry, /dohNameGoesToTheExit|trrServerNameGoesToTheExit|proxyLeavesNamesToTheExit|newProxyInfoForTheName/, 'TargetRegistry.js');
  const proxyInfo = registry.slice(registry.indexOf('  getProxyInfo('), registry.indexOf('\n  }\n', registry.indexOf('  getProxyInfo(')));
  assert.match(proxyInfo, /this\.proxyFor\(channel\.URI\.host, userContextIdOf\(channel\)\)/, 'the filter reads the context from the same function');
  const observer = read('NetworkObserver.js');
  // The rule lives in SessionRoute.js only (proxyInfoForChannel), and the browser's filter and the pingsender task's filter both ask it.
  assert.match(observer, /proxyFilter\.onProxyFilterResult\(proxyInfoForChannel\(proxy, channel\)\);/);
  assert.doesNotMatch(observer, /isTRRServiceChannel/, 'NetworkObserver.js: the rule is not written twice');
  assert.equal((read('SessionRoute.js').match(/channel\.isTRRServiceChannel/g) || []).length, 1, 'SessionRoute.js: the rule is written once');
  assert.doesNotMatch(observer, /newProxyInfoForTheName|dohNameGoesToTheExit/);
  for (const file of ['NetworkObserver.js', 'SessionRoute.js', 'TargetRegistry.js']) {
    assert.doesNotMatch(read(file), /network\.trr\.(uri|bootstrapAddr)/, file);
    assert.doesNotMatch(read(file), /trrServerNameGoesToTheExit|extraFlags/, file);
  }
  // The engine is asked in one place, for the entry roadEntry writes.
  const route = read('SessionRoute.js');
  assert.equal((route.match(/\.nameGoesToTheProxy\(/g) || []).length, 1, 'one call of the engine');
  assert.match(route, /nameGoesToTheProxy\(roadEntry\(proxy, proxy\.road, doh\), !!forTheDoHServer\)/);
});
