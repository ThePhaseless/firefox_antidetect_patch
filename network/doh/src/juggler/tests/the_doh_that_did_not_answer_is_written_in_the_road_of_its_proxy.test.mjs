// The confirmation of the DoH of a road, and what Juggler writes of its outcome.
//
// Behind a proxy that takes the NAME, the DoH of the session may not answer through that proxy; the engine confirms it when the road is
// born, as Mozilla confirms its DoH in mode 2 (nsIJugglerExitReflex.confirmTheDoHOfAContext, answered with true or false by the
// engine's own timer). Juggler asks it after it published the road, and writes the outcome in the entry of that road of the roads pref:
// the last token `doh-none` when the DoH did not answer, nothing when it did, nothing before it was asked (TrrPrefs.js, the grammar on
// top). The command that gave the road (Browser.setBrowserProxy, Browser.setContextProxy) answers after the confirmation, with the
// declaration of the road of the UDP. The outcome belongs to the road: a road of the same proxy that replaces it (the exit
// moved) starts with it and is confirmed again, a road of another proxy starts with none, and an answer that comes after the road
// changed is dropped.
//
// The real TargetRegistry, BrowserContext, SessionRoute.deriveRoad and TrrPrefs run here on stubs, with a service of the engine that
// answers the confirmation as a test says (_exit_reflex.mjs).
//
// Red on the old code: no confirmation was asked, no entry carried the token, the commands answered without it. Each test below reads
// the same state after an answer `true` (or no service, or an offline context) as the control that has no token.
//
// Run: node --test juggler/tests/the_doh_that_did_not_answer_is_written_in_the_road_of_its_proxy.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { CONTRACT, exitReflexService, giveTheEngine } from './_exit_reflex.mjs';
import { buildWorld } from './_engine.mjs';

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
// The one flag of nsIProxyInfo these tests read: the proxy info says that the proxy resolves the name.
const RESOLVES_HOST = 1;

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

const { roadEntry, roadsFor, trrStateFor, syncTrrPrefs } = (() => {
  const source = read('TrrPrefs.js').replace(/^export /gm, '');
  const scope = { Services: { prefs: {} }, URL };
  vm.createContext(scope);
  vm.runInContext(source + '\n;globalThis.__names = { roadEntry, roadsFor, trrStateFor, syncTrrPrefs };', scope);
  return scope.__names;
})();

const ROADS = 'network.trr.stealth.roads';
const URI = 'https://mozilla.cloudflare-dns.com/dns-query';
const V6 = '2001:db8::1';

// The user values of a pref branch. `failing` makes the write of the roads throw, as a pref that cannot be written does.
function fakePrefs() {
  const user = new Map();
  const state = { failing: false };
  const need = name => {
    if (!user.has(name))
      throw new Error('NS_ERROR_UNEXPECTED ' + name);
    return user.get(name);
  };
  const set = (name, value) => {
    if (state.failing && name === ROADS)
      throw new Error('NS_ERROR_FAILURE');
    user.set(name, value);
  };
  return {
    user, state,
    prefHasUserValue: name => user.has(name),
    getIntPref: need, getBoolPref: need,
    getStringPref: (name, fallback) => user.has(name) || fallback === undefined ? need(name) : fallback,
    setIntPref: set, setStringPref: set, setBoolPref: set,
    clearUserPref: name => { user.delete(name); },
  };
}

const roadOf = ({ v6 } = {}) => ({
  // port_80 'refused': the entry of the road is the same text with and without the port80 token, so the proof on the old code reaches its assertions (port 80 is not the subject here).
  forms: { name: 'accepted', address: 'accepted', port_80: 'refused' },
  exit: { v4: true, v6: v6 === true ? V6 : null, udp: 'none' },
});
const proxy = (host, { type = 'socks', v6 = false } = {}) => ({ type, host, port: 1080, bypass: [], road: roadOf({ v6 }) });
const FORMS = 'name,address';
// The entry of a road with a proxy, as TrrPrefs.js writes it; `doh` adds the last token.
const entry = (key, { type = 'socks5', v6 = false, doh = false } = {}) =>
  `${key}=${[type, FORMS, 'v4', v6 ? `v6:${V6}` : null, doh ? 'doh-none' : null].filter(Boolean).join(',')}`;
const DIRECT = '*=name,address,v4';

const tick = () => new Promise(resolve => setImmediate(resolve));

function deferred() {
  let resolve;
  const promise = new Promise(res => { resolve = res; });
  return { promise, resolve };
}

// A session: the real registry, SessionRoute and TrrPrefs, and a service of the engine whose confirmation answers what `confirm(id)` gives
// (a value, or a promise a test settles). `engine`: 'present' (the service), 'missing' (the registry finds no service: a build with no
// WebRTC), 'throws' (the method throws), 'rejects' (the promise is rejected).
function session({ confirm = () => true, engine = 'present' } = {}) {
  const prefs = fakePrefs();
  // The step of Mozilla between two attempts, small numbers of its own so that the doubling and the cap show.
  prefs.user.set('network.trr.retry-timeout-ms', 100);
  prefs.user.set('network.trr.max-retry-timeout-ms', 300);
  const clock = { now: 1000 };
  prefs.user.set('network.trr.uri', URI);
  prefs.user.set('network.trr.bootstrapAddr', '162.159.61.4');
  const reported = [];
  const certificateExceptions = new Map();
  const service = exitReflexService({ confirm });
  Object.assign(service, {
    declareLaunchUdpRoad() { return Promise.resolve(true); },
    declareContextUdpRoad() { return Promise.resolve(true); },
  });
  if (engine === 'throws')
    service.confirmTheDoHOfAContext = () => { throw new Error('NS_ERROR_FAILURE'); };
  if (engine === 'rejects')
    service.confirmTheDoHOfAContext = () => Promise.reject(new Error('NS_ERROR_ABORT'));
  const trr = { syncTrrPrefs, roadEntry };
  const routeScope = {
    Math, TextEncoder, btoa, String, Array,
    Cc: { '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({ newProxyInfoWithAuth: (...args) => ({ flags: args[7] }) }) } },
    Ci: { nsIHttpChannelInternal: class {}, nsIProxyInfo: { TRANSPARENT_PROXY_RESOLVES_HOST: RESOLVES_HOST }, nsICryptoHash: { SHA256: 3 } },
    ChromeUtils: { importESModule: () => trr, generateQI: () => ({}) },
    Services: { prefs },
  };
  // SessionRoute asks the service for the name of a SOCKS record in every engine; 'missing' leaves it out of the REGISTRY only.
  giveTheEngine(routeScope, { service });
  const route = load('SessionRoute.js', routeScope, ['deriveRoad', 'newProxyInfoFor', 'proxyForHost', 'proxyInfoForChannel']);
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
    Ci, Components: { results: Cr, utils: { reportError: e => reported.push(e) } },
    Cc: {
      '@mozilla.org/security/certoverride;1': { getService: () => ({
        setDisableAllSecurityChecksAndLetAttackersInterceptMyDataForUserContext: (id, on) => { certificateExceptions.set(id, on); },
      }) },
      ...(engine === 'missing' ? {} : { [CONTRACT]: { getService: iface => { assert.equal(iface, Ci.nsIJugglerExitReflex); return service; } } }),
    },
    ChromeUtils: { importESModule: () => modules, getAllDOMProcesses: () => [], now: () => clock.now },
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
  // A registry as the constructor leaves it, without the state of the DoH: the registry makes it on first use.
  const registry = Object.create(TargetRegistry.prototype);
  registry._browserProxy = null;
  registry._browserRoad = null;
  registry._browserProxyDecided = false;
  registry._browserProxyListeners = [];
  registry._proxiesWithClashingAuthCacheKeys = new Set();
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  const newContext = id => new BrowserContext(registry, id, false);
  const tellsTheName = record => !!(route.newProxyInfoFor(record).flags & RESOLVES_HOST);
  const tellsTheNameTo = (record, host) => !!(route.proxyInfoForChannel(record, { URI: { asciiHost: host } }).flags & RESOLVES_HOST);
  return { clock, registry, prefs, service, reported, certificateExceptions, newContext, tellsTheName, tellsTheNameTo, roads: () => prefs.user.get(ROADS) };
}

// The confirmations of a test, one deferred per ask, in the order they are asked.
function gates() {
  const asked = [];
  return { asked, confirm: id => { const d = deferred(); asked.push({ id, ...d }); return d.promise; } };
}

// A command's answer, observed: `done` is true once it settled.
function watch(promise) {
  const seen = { done: false };
  promise.then(() => { seen.done = true; });
  return seen;
}

test('the DoH of the road of the launch that did not answer is written as the last token of the entry `*`, one that answered writes nothing', async () => {
  for (const [answer, expected] of [[false, entry('*', { v6: true, doh: true })], [true, entry('*', { v6: true })]]) {
    const { registry, roads, service } = session({ confirm: () => answer });
    await registry.setBrowserProxy(proxy('gw.example', { v6: true }));
    assert.equal(roads(), expected, `answer ${answer}`);
    assert.deepEqual(service.confirmed, [0], 'the road of the launch is asked as id 0, once');
  }
});

test('the DoH of the road of a context that did not answer is written in the entry of that context only', async () => {
  for (const [answer, doh] of [[false, true], [true, false]]) {
    const { registry, roads, service, newContext } = session({ confirm: () => answer });
    await registry.setBrowserProxy(proxy('gw.example', { v6: true }));
    // The same answer for both roads here; the last case of this test tells them apart.
    const context = newContext('ctx-1');
    await context.setProxy(proxy('ctx.example'));
    assert.deepEqual(service.confirmed, [0, context.userContextId]);
    const launchDoh = answer === false;
    assert.equal(roads(), `${entry('*', { v6: true, doh: launchDoh })};${entry(context.userContextId, { doh })}`, `answer ${answer}`);
  }
  // Only the context's confirmation says false: the entry of the launch stays as it was.
  const { registry, roads, newContext } = session({ confirm: id => id === 0 });
  await registry.setBrowserProxy(proxy('gw.example'));
  const context = newContext('ctx-1');
  await context.setProxy(proxy('ctx.example'));
  assert.equal(roads(), `${entry('*')};${entry(context.userContextId, { doh: true })}`);
});

test('the proxy info of a SOCKS road that takes both forms tells the name once its DoH did not answer, and not before nor when it did', async () => {
  for (const [answer, told] of [[false, true], [true, false]]) {
    const launch = gates();
    const { registry, tellsTheName, newContext } = session({ confirm: launch.confirm });
    const record = proxy('gw.example');
    const command = registry.setBrowserProxy(record);
    await tick();
    assert.equal(tellsTheName(record), false, 'no outcome yet: the road sends the address');
    launch.asked[0].resolve(answer);
    await command;
    assert.equal(tellsTheName(record), told, `the launch, answer ${answer}`);

    const context = newContext('ctx-1');
    const own = proxy('ctx.example');
    const second = context.setProxy(own);
    await tick();
    launch.asked[1].resolve(answer);
    await second;
    assert.equal(tellsTheName(own), told, `a context, answer ${answer}`);
  }
});

test('a literal address behind a SOCKS road whose DoH did not answer is sent as an address, a name is sent as a name', async () => {
  const { registry, tellsTheNameTo } = session({ confirm: () => false });
  const record = proxy('gw.example', { v6: true });
  await registry.setBrowserProxy(record);
  assert.equal(tellsTheNameTo(record, 'site.example'), true, 'a name goes to the proxy');
  for (const literal of ['192.0.2.7', '2001:db8::1'])
    assert.equal(tellsTheNameTo(record, literal), false, `${literal} needs no lookup`);
  // The control: on a road that takes names only the proxy resolves every destination, the literal included.
  const namesOnly = { ...proxy('names.example'), road: { ...roadOf(), forms: { name: 'accepted', address: 'refused', port_80: 'accepted' } } };
  await registry.setBrowserProxy(namesOnly);
  assert.equal(tellsTheNameTo(namesOnly, '192.0.2.7'), true);
});

test('the default context behind the proxy of the launch is on the road of the launch: one confirmation, one outcome in both entries', async () => {
  for (const [answer, doh] of [[false, true], [true, false]]) {
    const { registry, roads, service, newContext, tellsTheName } = session({ confirm: () => answer });
    await registry.setBrowserProxy(proxy('gw.example'));
    const record = proxy('gw.example');
    await newContext(undefined).setProxy(record);
    assert.deepEqual(service.confirmed, [0], 'the road is confirmed once, by the command of the launch');
    assert.equal(roads(), `${entry('*', { doh })};${entry(0, { doh })}`, `answer ${answer}`);
    assert.equal(tellsTheName(record), doh, `answer ${answer}`);
  }
});

test('the default context behind a proxy that is not the launch one is on its own road, confirmed like any context', async () => {
  for (const other of [proxy('other.example'), { ...proxy('gw.example'), port: 1081 }, { ...proxy('gw.example'), username: 'u', password: 'p' },
    { ...proxy('gw.example'), type: 'http' }]) {
    const answers = [true, false];
    const { registry, roads, service, newContext } = session({ confirm: () => answers.shift() });
    await registry.setBrowserProxy(proxy('gw.example'));
    await newContext(undefined).setProxy(other);
    assert.deepEqual(service.confirmed, [0, 0], `${other.type} ${other.host}:${other.port}: asked again for the other road`);
    assert.equal(roads(), `${entry('*')};${entry(0, { type: other.type === 'http' ? 'http' : 'socks5', doh: true })}`);
  }
});

test('the command answers after the confirmation, and the road is published before it with no token', async () => {
  const launch = gates();
  const { registry, roads } = session({ confirm: launch.confirm });
  const answer = registry.setBrowserProxy(proxy('gw.example'));
  const seen = watch(answer);
  await tick();
  assert.equal(roads(), entry('*'), 'the road is published as the command ran, with no outcome yet');
  assert.equal(launch.asked.length, 1);
  assert.equal(seen.done, false, 'the launch command waits for the confirmation');
  launch.asked[0].resolve(false);
  await answer;
  assert.equal(seen.done, true);
  assert.equal(roads(), entry('*', { doh: true }));

  const own = gates();
  const second = session({ confirm: own.confirm });
  const context = second.newContext('ctx-1');
  const contextAnswer = context.setProxy(proxy('ctx.example'));
  const contextSeen = watch(contextAnswer);
  await tick();
  assert.equal(second.roads(), entry(context.userContextId), 'the road of the context is published with no outcome yet');
  assert.equal(contextSeen.done, false, 'the context command waits for the confirmation');
  own.asked[0].resolve(true);
  await contextAnswer;
  assert.equal(contextSeen.done, true);
  assert.equal(second.roads(), entry(context.userContextId), 'a confirmed DoH writes nothing');
});

test('a confirmation that comes after the road changed is dropped: another proxy, no proxy, another proxy of the context', async () => {
  // The launch: a second proxy replaces the first while its confirmation is out.
  let g = gates();
  let s = session({ confirm: g.confirm });
  const first = s.registry.setBrowserProxy(proxy('first.example'));
  await tick();
  const second = s.registry.setBrowserProxy(proxy('second.example'));
  await tick();
  g.asked[1].resolve(true);
  await second;
  g.asked[0].resolve(false);
  await first;
  assert.equal(s.roads(), entry('*'), 'the late answer of the first proxy does not mark the second');

  // The launch: no proxy replaces it.
  g = gates();
  s = session({ confirm: g.confirm });
  const pending = s.registry.setBrowserProxy(proxy('gw.example'));
  await tick();
  await s.registry.setNoBrowserProxy(roadOf());
  g.asked[0].resolve(false);
  await pending;
  assert.equal(s.roads(), DIRECT, 'the direct line carries no token');

  // A context: a second proxy replaces the first.
  g = gates();
  s = session({ confirm: g.confirm });
  const context = s.newContext('ctx-1');
  const one = context.setProxy(proxy('one.example'));
  await tick();
  const two = context.setProxy(proxy('two.example'));
  await tick();
  g.asked[1].resolve(true);
  await two;
  g.asked[0].resolve(false);
  await one;
  assert.equal(s.roads(), entry(context.userContextId), 'the late answer of the first proxy of the context does not mark the second');
});

test('the token goes when the road changes: a new proxy, no proxy; the control keeps it while the road is the same', async () => {
  let answer = false;
  const s = session({ confirm: () => answer });
  await s.registry.setBrowserProxy(proxy('gw.example'));
  assert.equal(s.roads(), entry('*', { doh: true }));
  // The same road asked again by another command of the session (a context joins): nothing changes the entry of the launch.
  const context = s.newContext('ctx-1');
  answer = true;
  await context.setProxy(proxy('ctx.example'));
  assert.equal(s.roads(), `${entry('*', { doh: true })};${entry(context.userContextId)}`, 'the token of the launch stays while its road is the same');
  // A new proxy for the launch whose DoH answers: no token.
  await s.registry.setBrowserProxy(proxy('other.example'));
  assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId)}`);
  // A new proxy whose DoH does not: the token again; then no proxy: the direct entry.
  answer = false;
  await s.registry.setBrowserProxy(proxy('third.example'));
  assert.equal(s.roads().startsWith(entry('*', { doh: true })), true);
  await s.registry.setNoBrowserProxy(roadOf());
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId)}`, 'no proxy: no token, and the entry of the context is its own');
  // And again a proxy: it does not inherit the token of the road that ended.
  answer = true;
  await s.registry.setBrowserProxy(proxy('fourth.example'));
  assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId)}`);

  // A context: its token goes with a new proxy of the context.
  answer = false;
  await context.setProxy(proxy('ctx2.example'));
  assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId, { doh: true })}`);
  answer = true;
  await context.setProxy(proxy('ctx3.example'));
  assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId)}`, 'a new proxy of the context has no outcome');
});

// The exit moved and the proxy did not: the commands are called again with the same proxy and the road of the new exit.
const moved = host => proxy(host, { v6: true });
// The launch and a context with a proxy of its own, both with a DoH that did not answer; `asked` collects the confirmations that follow.
async function bothMute() {
  const g = gates();
  let hold = false;
  const s = session({ confirm: id => hold ? g.confirm(id) : false });
  await s.registry.setBrowserProxy(proxy('gw.example'));
  const context = s.newContext('ctx-1');
  await context.setProxy(proxy('ctx.example'));
  hold = true;
  const published = [];
  const write = s.prefs.setStringPref;
  s.prefs.setStringPref = (name, value) => {
    write(name, value);
    if (name === ROADS)
      published.push(value);
  };
  const id = context.userContextId;
  return { ...s, context, id, asked: g.asked, published };
}

test('a road of the same proxy starts with the outcome of the one it replaces: no publication loses the token before the new answer', async () => {
  const s = await bothMute();
  assert.equal(s.roads(), `${entry('*', { doh: true })};${entry(s.id, { doh: true })}`);
  const launch = s.registry.setBrowserProxy(moved('gw.example'));
  const context = s.context.setProxy(moved('ctx.example'));
  await tick();
  assert.equal(s.asked.length, 2, 'both roads are confirmed again');
  assert.equal(s.published.length > 0, true);
  for (const roads of s.published) {
    for (const road of roads.split(';'))
      assert.equal(road.endsWith(',doh-none'), true, road);
  }
  assert.equal(s.roads(), `${entry('*', { v6: true, doh: true })};${entry(s.id, { v6: true, doh: true })}`);
  // Still mute: nothing to publish again.
  const before = s.published.length;
  s.asked.forEach(ask => ask.resolve(false));
  await Promise.all([launch, context]);
  assert.equal(s.published.length, before);
});

test('the new confirmation of the same proxy that answers takes the token away, with one publication', async () => {
  const s = await bothMute();
  const launch = s.registry.setBrowserProxy(moved('gw.example'));
  await tick();
  let before = s.published.length;
  s.asked[0].resolve(true);
  await launch;
  assert.equal(s.published.length, before + 1);
  assert.equal(s.roads(), `${entry('*', { v6: true })};${entry(s.id, { doh: true })}`);

  const context = s.context.setProxy(moved('ctx.example'));
  await tick();
  before = s.published.length;
  s.asked[1].resolve(true);
  await context;
  assert.equal(s.published.length, before + 1);
  assert.equal(s.roads(), `${entry('*', { v6: true })};${entry(s.id, { v6: true })}`);
});

test('another proxy or other credentials inherit no outcome', async () => {
  const others = host => [
    proxy('other.example'),
    proxy(host, { type: 'http' }),
    { ...proxy(host), port: 1081 },
    { ...proxy(host), username: 'other', password: 'secret' },
  ];
  for (const record of others('gw.example')) {
    const s = await bothMute();
    s.registry.setBrowserProxy(record);
    await tick();
    assert.equal(s.roads().split(';')[0].includes('doh-none'), false, `launch: ${s.roads()}`);
  }
  for (const record of others('ctx.example')) {
    const s = await bothMute();
    s.context.setProxy(record);
    await tick();
    assert.equal(s.roads().split(';')[1].includes('doh-none'), false, `context: ${s.roads()}`);
  }
});

test('the late answer of the record that was replaced by one of the same proxy is dropped', async () => {
  const g = gates();
  const s = session({ confirm: g.confirm });
  const first = s.registry.setBrowserProxy(proxy('gw.example'));
  await tick();
  const second = s.registry.setBrowserProxy(moved('gw.example'));
  await tick();
  g.asked[1].resolve(true);
  await second;
  g.asked[0].resolve(false);
  await first;
  assert.equal(s.roads(), entry('*', { v6: true }));
});

test('an offline context called again with the same proxy asks nothing and keeps the outcome', async () => {
  const s = await bothMute();
  s.context.forceOffline = true;
  await s.context.setProxy(moved('ctx.example'));
  assert.equal(s.asked.length, 0);
  assert.equal(s.roads(), `${entry('*', { doh: true })};${entry(s.id, { v6: true, doh: true })}`);
});

test('a pref that cannot be written after a new confirmation answered is reported, and the outcome kept stays', async () => {
  const s = await bothMute();
  const launch = s.registry.setBrowserProxy(moved('gw.example'));
  const context = s.context.setProxy(moved('ctx.example'));
  await tick();
  const before = s.roads();
  s.prefs.state.failing = true;
  s.asked.forEach(ask => ask.resolve(true));
  await Promise.all([launch, context]);
  s.prefs.state.failing = false;
  assert.equal(s.reported.length, 2);
  s.registry._deriveRoad();
  assert.equal(s.roads(), before);
});

test('a command that is refused leaves the outcome of the road it did not replace', async () => {
  const s = session({ confirm: () => false });
  await s.registry.setBrowserProxy(proxy('gw.example'));
  const context = s.newContext('ctx-1');
  await context.setProxy(proxy('ctx.example'));
  const before = s.roads();
  assert.equal(before, `${entry('*', { doh: true })};${entry(context.userContextId, { doh: true })}`);
  // The roads cannot be written: the command is refused, the state is the one before, the outcomes of the two roads are the ones before.
  s.prefs.state.failing = true;
  assert.throws(() => s.registry.setBrowserProxy(proxy('new.example')), /NS_ERROR_FAILURE/);
  assert.throws(() => context.setProxy(proxy('newctx.example')), /NS_ERROR_FAILURE/);
  s.prefs.state.failing = false;
  assert.equal(s.roads(), before);
  s.registry._deriveRoad();
  assert.equal(s.roads(), before, 'the registry still holds the outcomes, and writes them again');
});

test('a context that ended keeps the token of its road', async () => {
  const s = session({ confirm: () => false });
  await s.registry.setNoBrowserProxy(roadOf());
  const context = s.newContext('ctx-1');
  await context.setProxy(proxy('ctx.example'));
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId, { doh: true })}`);
  await context.destroy();
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId, { doh: true })}`, 'the entry of an ended context stays, with its outcome');
  // A context born after does not inherit it.
  const next = s.newContext('ctx-2');
  await next.setProxy(proxy('next.example'));
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId, { doh: true })};${entry(next.userContextId, { doh: true })}`);
});

test('an answer that comes after the context ended is kept: the entry of an ended context stays', async () => {
  const g = gates();
  const s = session({ confirm: g.confirm });
  await s.registry.setNoBrowserProxy(roadOf());
  const context = s.newContext('ctx-1');
  const answer = context.setProxy(proxy('ctx.example'));
  await tick();
  await context.destroy();
  g.asked[0].resolve(false);
  await answer;
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId, { doh: true })}`);
});

// The start of a navigation of a context of a road whose DoH did not answer: what NetworkObserver's caller does (retryTheDoHOfTheRoad).
const navigate = async (s, context) => { s.registry.retryTheDoHOfTheRoad?.(context); await tick(); };

test('a road with the mark is asked again when a navigation starts and no sooner than the step of Mozilla, which doubles up to its cap', async () => {
  const s = session({ confirm: () => false });
  await s.registry.setBrowserProxy(proxy('gw.example'));
  const context = s.newContext('ctx-1');
  const asked = () => s.service.confirmed.length;
  assert.equal(asked(), 1, 'the birth of the road');
  // The steps: 100, 200, 300 (the cap), 300. Each is measured from the last answer.
  for (const step of [100, 200, 300, 300]) {
    const before = asked();
    s.clock.now += step - 1;
    await navigate(s, context);
    assert.equal(asked(), before, `no attempt before ${step} ms`);
    s.clock.now += 1;
    await navigate(s, context);
    assert.equal(asked(), before + 1, `one attempt after ${step} ms`);
  }
  // With no navigation there is no attempt, however long the session waits.
  const before = asked();
  s.clock.now += 1000000;
  await tick();
  assert.equal(asked(), before);
});

test('one attempt at a time, and the answer takes the mark away from the road; a road with no mark is not asked', async () => {
  const g = gates();
  const s = session({ confirm: g.confirm });
  const launched = s.registry.setBrowserProxy(proxy('gw.example'));
  await tick();
  g.asked[0].resolve(false);
  await launched;
  assert.equal(s.roads(), entry('*', { doh: true }));
  const context = s.newContext('ctx-1');
  s.clock.now += 100;
  await navigate(s, context);
  s.clock.now += 100000;
  await navigate(s, context);
  assert.equal(g.asked.length, 2, 'the second navigation finds an attempt in flight');
  g.asked[1].resolve(true);
  await tick();
  assert.equal(s.roads(), entry('*'), 'the mark is gone');
  s.clock.now += 100000;
  await navigate(s, context);
  assert.equal(g.asked.length, 2, 'nothing to ask of a road with no mark');
});

test('a context with a proxy of its own is asked for its own road, and an answer that comes after the proxy changed is dropped', async () => {
  const g = gates();
  const s = session({ confirm: g.confirm });
  await s.registry.setNoBrowserProxy(roadOf());
  const context = s.newContext('ctx-1');
  const set = context.setProxy(proxy('ctx.example'));
  await tick();
  g.asked[0].resolve(false);
  await set;
  s.clock.now += 100;
  await navigate(s, context);
  assert.equal(g.asked.length, 2, 'the navigation asks the road of its context');
  assert.equal(g.asked[1].id, context.userContextId);
  const other = context.setProxy(proxy('other.example'));
  await tick();
  g.asked[2].resolve(false);
  await other;
  g.asked[1].resolve(true);
  await tick();
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId, { doh: true })}`, 'the old road\'s answer writes nothing');
});

test('a context that is offline asks no confirmation and its command answers, and so does a build with no service', async () => {
  const s = session({ confirm: () => false });
  await s.registry.setNoBrowserProxy(roadOf());
  const context = s.newContext('ctx-1');
  context.setForceOffline(true);
  await context.setProxy(proxy('ctx.example'));
  assert.deepEqual(s.service.confirmed, [], 'an offline context opens no connection to the DoH server');
  assert.equal(s.roads(), `${DIRECT};${entry(context.userContextId)}`);

  const none = session({ engine: 'missing' });
  await none.registry.setBrowserProxy(proxy('gw.example'));
  const online = none.newContext('ctx-1');
  await online.setProxy(proxy('ctx.example'));
  assert.equal(none.roads(), `${entry('*')};${entry(online.userContextId)}`, 'no service: the road of before');
  assert.deepEqual(none.reported, []);
});

test('an error of the service is reported and counts as a DoH that is not marked: the command still answers', async () => {
  for (const engine of ['throws', 'rejects']) {
    const s = session({ engine });
    await s.registry.setBrowserProxy(proxy('gw.example'));
    const context = s.newContext('ctx-1');
    await context.setProxy(proxy('ctx.example'));
    assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId)}`, engine);
    assert.equal(s.reported.length, 2, `${engine}: each error is reported`);
  }
});

test('a pref that cannot be written after a DoH that did not answer is reported, the road stays as it was, and the command answers', async () => {
  const g = gates();
  const s = session({ confirm: g.confirm });
  const answer = s.registry.setBrowserProxy(proxy('gw.example'));
  await tick();
  s.prefs.state.failing = true;
  g.asked[0].resolve(false);
  await answer;
  s.prefs.state.failing = false;
  assert.equal(s.roads(), entry('*'));
  assert.equal(s.reported.length, 1);
  // The outcome was not kept: the next publication of the roads does not carry a token the pref never had.
  s.registry._deriveRoad();
  assert.equal(s.roads(), entry('*'));
});

test('the question about the name of a page carries the token only once the DoH of that road did not answer, the one about the DoH server never', async () => {
  for (const answer of [false, true]) {
    const s = session({ confirm: () => answer });
    await s.registry.setBrowserProxy(proxy('gw.example'));
    const context = s.newContext('ctx-1');
    await context.setProxy(proxy('ctx.example'));
    const carrying = s.service.asked.filter(([text]) => /doh-none/.test(text));
    assert.equal(carrying.length, answer ? 0 : 2, `answer ${answer}: one question per road whose DoH did not answer`);
    assert.ok(carrying.every(([, theDoHServer]) => theDoHServer === false), 'the DoH server is asked as before');
    assert.ok(s.service.asked.slice(0, 2).every(([text]) => !/doh-none/.test(text)), 'the road is born with no outcome');
  }
});

test('an entry with no outcome is the text it was before the argument existed, byte for byte', () => {
  const road = {
    forms: { name: 'accepted', address: 'refused', port_80: 'accepted' },
    exit: { v4: true, v6: V6, udp: 'whole' },
  };
  const http = { type: 'http' };
  const socks = { type: 'socks' };
  const socks4 = { type: 'socks4' };
  // The literal text of each, written once here and equal to the one of the code before the change.
  assert.equal(roadEntry(http, road), `http,name,v4,v6:${V6}`);
  assert.equal(roadEntry(socks, road), `socks5,name,v4,v6:${V6}`);
  assert.equal(roadEntry(socks4, road), `socks4,name,v4,v6:${V6}`);
  assert.equal(roadEntry(null, road), `name,v4,v6:${V6}`);
  for (const proxyRecord of [http, socks, socks4, null]) {
    for (const outcome of [undefined, null, '', 'ok', 'confirmed', true, false])
      assert.equal(roadEntry(proxyRecord, road, outcome), roadEntry(proxyRecord, road), `outcome ${String(outcome)} is no token`);
  }
  // The token, last, on every typed road; and not on the direct line (no proxy, no DoH through it).
  assert.equal(roadEntry(http, road, 'none'), `http,name,v4,v6:${V6},doh-none`);
  assert.equal(roadEntry(socks, road, 'none'), `socks5,name,v4,v6:${V6},doh-none`);
  assert.equal(roadEntry(socks4, road, 'none'), `socks4,name,v4,v6:${V6},doh-none`);
  assert.equal(roadEntry(null, road, 'none'), roadEntry(null, road));
  const bare = { forms: { name: 'unmeasured', address: 'unmeasured', port_80: 'unmeasured' }, exit: { v4: true, v6: null, udp: 'none' } };
  assert.equal(roadEntry(socks, bare, 'none'), 'socks5,v4,doh-none', 'the road nothing was measured on takes the token too, last');

  // The writers that carry it: the callers that do not pass it get the text of before.
  const withContexts = [{ userContextId: 4, proxy: { ...socks, road } }, { userContextId: 2, proxy: { ...http, road } }];
  const browser = { ...socks, road };
  assert.equal(roadsFor(browser, road, withContexts), roadsFor(browser, road, withContexts, undefined));
  assert.equal(roadsFor(browser, road, withContexts), [
    `*=socks5,name,v4,v6:${V6}`,
    `2=http,name,v4,v6:${V6}`,
    `4=socks5,name,v4,v6:${V6}`,
  ].join(';'));
  assert.equal(roadsFor(browser, road, withContexts, 'none'), [
    `*=socks5,name,v4,v6:${V6},doh-none`,
    `2=http,name,v4,v6:${V6}`,
    `4=socks5,name,v4,v6:${V6}`,
  ].join(';'));
  const marked = [{ userContextId: 4, proxy: { ...socks, road }, doh: 'none' }, { userContextId: 2, proxy: { ...http, road } }];
  assert.equal(roadsFor(null, null, marked), `2=http,name,v4,v6:${V6};4=socks5,name,v4,v6:${V6},doh-none`);
  assert.equal(trrStateFor(browser, road, withContexts).roads, roadsFor(browser, road, withContexts));
  assert.equal(trrStateFor(browser, road, withContexts, 'none').roads, roadsFor(browser, road, withContexts, 'none'));
  assert.equal(trrStateFor(null, road, [], 'none').writes.length, 0, 'no proxy at all: nothing is held, the token is no state of the direct line');
  assert.equal(trrStateFor(null, road, [], 'none').roads, `*=${roadEntry(null, road)}`);

  // syncTrrPrefs: the call of before (four arguments) writes the roads of before, the new one the token.
  const before = fakePrefs();
  before.user.set('network.trr.uri', URI);
  syncTrrPrefs(browser, road, withContexts, before);
  assert.equal(before.user.get(ROADS), roadsFor(browser, road, withContexts));
  const after = fakePrefs();
  after.user.set('network.trr.uri', URI);
  syncTrrPrefs(browser, road, withContexts, after, 'none');
  assert.equal(after.user.get(ROADS), roadsFor(browser, road, withContexts, 'none'));
  assert.match(after.user.get(ROADS), /^\*=[^;]*,doh-none;/);
});

test('the grammar on top of TrrPrefs.js names the token, and every writer takes the outcome as an optional last argument', () => {
  const text = read('TrrPrefs.js');
  assert.match(text, /\|\s*doh-none\s+the DoH of the road did not answer its confirmation/);
  assert.match(text, /export function roadEntry\(proxy, road, doh\)/);
  assert.match(text, /export function roadsFor\(browserProxy, browserRoad, contexts, browserDoH\)/);
  assert.match(text, /export function trrStateFor\(browserProxy, browserRoad, contexts, browserDoH\)/);
  assert.match(text, /export function syncTrrPrefs\(browserProxy, browserRoad, contexts, prefs = Services\.prefs, browserDoH = undefined\)/);
  assert.match(read('SessionRoute.js'), /export function deriveRoad\(browserProxy, browserRoad, contexts, prefs = Services\.prefs, browserDoH = undefined\)/);
  // The only place that decides there is a token is the outcome the engine gave: Juggler writes no timer and no number for it.
  const registry = read('TargetRegistry.js');
  const confirm = registry.slice(registry.indexOf('function confirmTheDoH('), registry.indexOf('function warmTheDoHOfTheFirstPage'));
  assert.doesNotMatch(confirm, /setTimeout|Date\.now|performance\.now|\b\d{3,}\b/, 'no timer and no threshold in the confirmation');
});

test('the start of a navigation asks the registry for its context, a subresource does not', () => {
  const world = buildWorld();
  const context = { browserContextId: 'ctx-1' };
  const asked = [];
  world.registry.browserContextForUserContextId = () => context;
  world.registry.retryTheDoHOfTheRoad = browserContext => asked.push(browserContext);
  for (const main of [false, true]) {
    const channel = world.engine.newChannel({ url: 'http://site.test/', userContextId: 7 });
    channel.isMainDocumentChannel = main;
    world.observer._onRequest(channel, 'http-on-modify-request');
    assert.deepEqual(asked, main ? [context] : [], `main document: ${main}`);
  }
});

// A default context that begins to ignore certificate errors after the road of the launch did not believe its DoH (a persistent launch
// with ignore_https_errors: the command of the exception comes after the command of the proxy).
async function refusedAtTheBirth({ confirm } = {}) {
  const g = gates();
  const s = session({ confirm: confirm ?? g.confirm });
  const launch = s.registry.setBrowserProxy(proxy('gw.example'));
  await tick();
  g.asked[0]?.resolve(false);
  await launch;
  return { g, s, context: s.newContext(undefined) };
}

test('the default context that begins to ignore certificate errors asks the refused DoH again, and its command answers after the answer', async () => {
  const { g, s, context } = await refusedAtTheBirth();
  assert.equal(s.roads(), entry('*', { doh: true }));
  const command = context.setIgnoreHTTPSErrors(true);
  await tick();
  assert.equal(g.asked.length, 2, 'the DoH of the road of the launch is asked once more');
  assert.equal(s.certificateExceptions.get(0), true, 'after the exception is in place');
  const seen = watch(Promise.resolve(command));
  await tick();
  assert.equal(seen.done, false, 'the command waits for the answer');
  g.asked[1].resolve(true);
  await command;
  assert.equal(s.roads(), entry('*'), 'the road of the launch has no mark when the command answers');
});

test('a DoH that fails again keeps the mark, and the command answers with no error', async () => {
  const { g, s, context } = await refusedAtTheBirth();
  const command = context.setIgnoreHTTPSErrors(true);
  await tick();
  assert.equal(g.asked.length, 2);
  g.asked[1].resolve(false);
  await command;
  assert.equal(s.roads(), entry('*', { doh: true }));
  assert.equal(s.reported.length, 0);
});

test('a navigation during that attempt makes no second one', async () => {
  const { g, s, context } = await refusedAtTheBirth();
  const command = context.setIgnoreHTTPSErrors(true);
  await tick();
  assert.equal(g.asked.length, 2, 'the attempt of the command is on the way');
  s.clock.now += 1000000;
  await navigate(s, context);
  assert.equal(g.asked.length, 2);
  g.asked[1].resolve(true);
  await command;
});

test('an attempt already on the way is waited for, and one more is made only after it, if the mark is still there', async () => {
  for (const [first, asks] of [[true, 2], [false, 3]]) {
    const { g, s, context } = await refusedAtTheBirth();
    s.clock.now += 1000000;
    await navigate(s, context);
    assert.equal(g.asked.length, 2, 'the attempt of the navigation');
    const command = context.setIgnoreHTTPSErrors(true);
    await tick();
    assert.equal(g.asked.length, 2, 'never two at once');
    g.asked[1].resolve(first);
    await tick();
    assert.equal(g.asked.length, asks, `first answer ${first}`);
    g.asked[2]?.resolve(true);
    await command;
    assert.equal(s.roads(), entry('*'), `first answer ${first}`);
  }
});

test('the command asks nothing for a DoH already believed, for `false`, for a context of its own or for a road of its own', async () => {
  const believed = session();
  await believed.registry.setBrowserProxy(proxy('gw.example'));
  assert.equal(believed.newContext(undefined).setIgnoreHTTPSErrors(true), undefined);
  assert.equal(believed.service.confirmed.length, 1);

  const refused = session({ confirm: () => false });
  await refused.registry.setBrowserProxy(proxy('gw.example'));
  const ownRoad = refused.newContext(undefined);
  await ownRoad.setProxy(proxy('other.example'));
  const asked = refused.service.confirmed.length;
  assert.equal(ownRoad.setIgnoreHTTPSErrors(true), undefined, 'the default context behind a proxy of its own');
  assert.equal(refused.newContext('ctx-1').setIgnoreHTTPSErrors(true), undefined, 'a context that is not the default one');
  assert.equal(refused.service.confirmed.length, asked);

  const off = session({ confirm: () => false });
  await off.registry.setBrowserProxy(proxy('gw.example'));
  const context = off.newContext(undefined);
  assert.equal(context.setIgnoreHTTPSErrors(false), undefined);
  context.forceOffline = true;
  assert.equal(context.setIgnoreHTTPSErrors(true), undefined);
  assert.equal(off.service.confirmed.length, 1);
});

// A lookup of the session that got no answer (the observer of `stealth-doh-lookup-failed`): the road that was born with its DoH answering is confirmed again.
test('a lookup that failed on a road whose DoH answered at birth asks the confirmation again: false writes the token, true changes nothing', async () => {
  for (const [later, doh] of [[false, true], [true, false]]) {
    let first = true;
    const s = session({ confirm: () => (first ? true : later) });
    await s.registry.setBrowserProxy(proxy('gw.example'));
    const context = s.newContext('ctx-1');
    await context.setProxy(proxy('ctx.example'));
    first = false;
    const before = s.service.confirmed.length;
    s.clock.now += 1000;
    s.registry.confirmTheDoHOfARoadThatFailed(context.userContextId);
    await tick();
    assert.equal(s.service.confirmed.length, before + 1, `answer ${later}`);
    assert.equal(s.roads(), `${entry('*')};${entry(context.userContextId, { doh })}`, `answer ${later}`);
    // A road that carries the token is left to the retry of a navigation.
    s.clock.now += 1000;
    s.registry.confirmTheDoHOfARoadThatFailed(context.userContextId);
    await tick();
    assert.equal(s.service.confirmed.length, before + (doh ? 1 : 2), `answer ${later}`);
  }
});
