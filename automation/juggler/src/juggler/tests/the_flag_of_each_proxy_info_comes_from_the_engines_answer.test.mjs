// J4: the flag TRANSPARENT_PROXY_RESOLVES_HOST of each proxy info of a SOCKS record comes from the engine's answer for the entry of the
// record, and from nothing else.
//
// A record of the session has two proxy infos (SessionRoute.newProxyInfoFor): the one of the pages and the one of the DoH service channel.
// For a SOCKS record (socks, socks4) each has the flag exactly when nsIJugglerExitReflex.nameGoesToTheProxy(roadEntry(proxy, proxy.road),
// forTheDoHServer) says so (the XPCOM face of StealthNameGoesToTheProxy, netwerk/base/StealthRoute.cpp); an http or https record never asks
// and never has it. deriveRoad builds both infos of every record it accepts, so an engine that cannot answer refuses the command before any
// pref is written, as a road it cannot express does. Juggler derives nothing from the type of the proxy, the forms or the family of the exit.
//
// The engine of these tests records what it was asked and answers by a table that mirrors StealthRouteFor's mNameToProxy
// (_exit_reflex.mjs); where a test needs to show that the flag follows the ENGINE and not a rule of Juggler's, it replaces the table with an
// answer that no rule would give (always yes, always no).
//
// Each test is red on the code before this commit: there newProxyInfoFor(proxy) took one argument, the pages' proxy info never had the flag,
// the DoH name's had it by a rule of Juggler's on the family of the exit (and SOCKS4's too), and nothing asked the engine for a record. The
// negative control is in the file ('what the old rule would give').
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { exitReflexService, giveTheEngine, nameGoesToTheProxy } from './_exit_reflex.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8');
const stripExports = text => text.replace(/^export /gm, '');

const idl = fs.readFileSync(path.join(JUGGLER, '..', 'netwerk/base/nsIProxyInfo.idl'), 'utf8');
function constant(name) {
  const m = idl.match(new RegExp(`const\\s+unsigned\\s+(?:short|long)\\s+${name}\\s*=\\s*([^;]+);`));
  assert.ok(m, `${name} is declared in nsIProxyInfo.idl`);
  const shift = m[1].trim().match(/^1\s*<<\s*(\d+)$/);
  return shift ? 1 << Number(shift[1]) : Number(m[1].trim());
}
const RESOLVES_HOST = constant('TRANSPARENT_PROXY_RESOLVES_HOST');
const ALWAYS_TUNNEL_VIA_PROXY = constant('ALWAYS_TUNNEL_VIA_PROXY');
const CARRIES_COHERENT_UDP = constant('CARRIES_COHERENT_UDP');
const FLAGS = 7; // aFlags in newProxyInfoWithAuth
const ROADS = 'network.trr.stealth.roads';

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
    getStringPref: (name, fallback) => user.has(name) || fallback === undefined ? need(name) : fallback,
    setIntPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    setStringPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    setBoolPref: (name, v) => { log.push(['set', name, v]); user.set(name, v); },
    clearUserPref: name => { log.push(['clear', name]); user.delete(name); },
  };
}

// The real SessionRoute (deriveRoad, newProxyInfoFor), TrrPrefs and GoneContexts on stubs of the engine: the proxy service records every
// proxy info it builds, the engine's service every question.
function world({ answer, missing = false } = {}) {
  const built = [];
  const prefs = fakePrefs();
  prefs.user.set('network.trr.uri', 'https://doh.example.test/dns-query');   // the core's declaration
  const modules = {};
  const load = (file, scope, names) => {
    vm.createContext(scope);
    vm.runInContext(stripExports(read(file)) + `\n;this.__names = { ${names.join(', ')} };`, scope, { filename: file });
    return scope.__names;
  };
  modules['TrrPrefs.js'] = load('TrrPrefs.js', { Services: { prefs }, URL }, ['syncTrrPrefs', 'roadEntry']);
  modules['GoneContexts.js'] = load('GoneContexts.js', {}, ['GoneContexts']);
  const scope = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { const info = { args }; built.push(info); return info; },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return { init() {}, update(b, n) { h.update(Buffer.from(b.slice(0, n))); }, finish() { return h.digest('latin1'); } };
      } },
    },
    Ci: { nsIProxyInfo: { TRANSPARENT_PROXY_RESOLVES_HOST: RESOLVES_HOST, ALWAYS_TUNNEL_VIA_PROXY, CARRIES_COHERENT_UDP }, nsICryptoHash: { SHA256: 3 } },
    ChromeUtils: { importESModule: url => modules[url.split('/').pop()] },
    Services: { prefs }, Components: {}, Cr: {},
  };
  const service = exitReflexService(answer ? { answer } : {});
  giveTheEngine(scope, { service, missing });
  const { deriveRoad, newProxyInfoFor } = load('SessionRoute.js', scope, ['deriveRoad', 'newProxyInfoFor']);
  return { prefs, built, service, deriveRoad, newProxyInfoFor, roadEntry: modules['TrrPrefs.js'].roadEntry, GoneContexts: modules['GoneContexts.js'].GoneContexts };
}

const road = ({ forms, v4, v6, udp = 'none' } = {}) => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted', ...forms },
  exit: { v4: v4 !== false, v6: v6 === true || v4 === false ? '2001:db8::1' : null, udp },
});
const NAMES_ONLY = { name: 'accepted', address: 'refused', port_80: 'accepted' };
const record = (type, host, theRoad) => ({ type, host, port: 1080, bypass: [], road: theRoad });
const has = info => (info.args[FLAGS] & RESOLVES_HOST) !== 0;

test('J4: each proxy info of a SOCKS record has the flag when the engine says the name goes to the proxy, and the engine is asked for the entry of the record', () => {
  const { deriveRoad, newProxyInfoFor, service, roadEntry, prefs } = world();
  const records = [
    record('socks', 'a.example', road({ forms: NAMES_ONLY })),                  // the name, for the pages and for the DoH server
    record('socks', 'b.example', road({ v4: false })),                          // an address for a page, the name for the DoH server
    record('socks', 'c.example', road()),                                       // an address for both
    record('socks4', 'd.example', road({ forms: NAMES_ONLY, v4: false })),      // never a name
  ];
  const expected = [[true, true], [false, true], [false, false], [false, false]];
  deriveRoad(null, road(), records.map((proxy, i) => ({ userContextId: i + 1, proxy })), prefs);
  records.forEach((proxy, i) => {
    assert.equal(has(newProxyInfoFor(proxy)), expected[i][0], `${proxy.host}: the pages' proxy info`);
    assert.equal(has(newProxyInfoFor(proxy, true)), expected[i][1], `${proxy.host}: the proxy info of the DoH service channel`);
  });
  const entries = records.map(proxy => roadEntry(proxy, proxy.road));
  assert.deepEqual(service.asked, entries.flatMap(entry => [[entry, false], [entry, true]]),
      'the engine is asked once for each of the two proxy infos of each record, with the entry the roads pref carries for it, in order');
  // The same entries are what the pref carries (one writer of the entry text).
  for (const entry of entries)
    assert.ok(prefs.user.get(ROADS).includes(entry), entry);
});

test('J4: the flag follows the ENGINE, not a rule of Juggler: an engine that says yes to everything flags every SOCKS record, one that says no flags none, and an http record is never asked', () => {
  for (const [label, answer, expectFlag] of [['yes', () => true, true], ['no', () => false, false]]) {
    const { deriveRoad, newProxyInfoFor, service, prefs } = world({ answer });
    const proxies = [
      record('socks', 'a.example', road({ forms: NAMES_ONLY })),
      record('socks', 'b.example', road()),
      record('socks4', 'c.example', road()),
    ];
    const http = record('http', 'd.example', road({ forms: NAMES_ONLY }));
    const https = record('https', 'e.example', road({ v4: false }));
    deriveRoad(null, road(), [...proxies, http, https].map((proxy, i) => ({ userContextId: i + 1, proxy })), prefs);
    for (const proxy of proxies) {
      assert.equal(has(newProxyInfoFor(proxy)), expectFlag, `${label}: ${proxy.type} ${proxy.host}, pages`);
      assert.equal(has(newProxyInfoFor(proxy, true)), expectFlag, `${label}: ${proxy.type} ${proxy.host}, DoH`);
    }
    for (const proxy of [http, https]) {
      assert.equal(has(newProxyInfoFor(proxy)), false, `${label}: ${proxy.type}`);
      assert.equal(has(newProxyInfoFor(proxy, true)), false, `${label}: ${proxy.type}`);
    }
    assert.equal(service.asked.length, proxies.length * 2, `${label}: asked for the SOCKS records only`);
  }
});

test('J4: what the old rule would give is not what the engine says (negative control)', () => {
  // The code before this commit: the pages' proxy info never had the flag; the proxy info of the DoH name of an exit without IPv4 had it, for
  // SOCKS and for SOCKS4, by a rule of Juggler's on the family of the exit.
  const old = (proxy, theDoHServer) => theDoHServer && (proxy.type === 'socks' || proxy.type === 'socks4') && proxy.road.exit.v4 === false;
  const namesOnly = record('socks', 'a.example', road({ forms: NAMES_ONLY }));
  const socks4 = record('socks4', 'd.example', road({ forms: NAMES_ONLY, v4: false }));
  const { newProxyInfoFor, deriveRoad, prefs } = world();
  deriveRoad(null, road(), [{ userContextId: 1, proxy: namesOnly }, { userContextId: 2, proxy: socks4 }], prefs);
  assert.equal(old(namesOnly, false), false);
  assert.equal(has(newProxyInfoFor(namesOnly)), true, 'a road that sends the name: the pages\' proxy info has the flag now');
  assert.equal(old(socks4, true), true);
  assert.equal(has(newProxyInfoFor(socks4, true)), false, 'SOCKS4 never has the flag now (StaticPrefList.yaml:16027-16030)');
  assert.equal(nameGoesToTheProxy('socks4,name,v6:2001:db8::1', true), false);
});

test('J4: the same record gives the same object twice, and deriveRoad builds each of its two proxy infos once, whatever the number of calls', () => {
  const { deriveRoad, newProxyInfoFor, built, service, prefs } = world();
  const browser = record('socks', 'gw.example', road({ forms: NAMES_ONLY, udp: 'whole' }));
  const own = record('socks', 'ctx.example', road({ v4: false }));
  for (let i = 0; i < 3; i++)
    deriveRoad(browser, browser.road, [{ userContextId: 7, proxy: own }], prefs);
  assert.equal(built.length, 4, 'two for each of the two records, built by the first call');
  assert.equal(service.asked.length, 4, 'and asked about once each');
  const pages = newProxyInfoFor(browser);
  const doh = newProxyInfoFor(browser, true);
  assert.notEqual(pages, doh);
  assert.equal(newProxyInfoFor(browser), pages);
  assert.equal(newProxyInfoFor(browser, true), doh);
  assert.equal(built.length, 4, 'nothing is built again');
});

test('J4: the other flags stay: the UDP flag of a SOCKS5 whose exit has the UDP of its TCP, and the tunnel flag of an http or https proxy', () => {
  const { deriveRoad, newProxyInfoFor, prefs } = world();
  const socks = record('socks', 'a.example', road({ forms: NAMES_ONLY, udp: 'whole' }));
  const socks4 = record('socks4', 'b.example', road({ udp: 'whole' }));
  const http = record('http', 'c.example', road({ udp: 'whole' }));
  const https = record('https', 'd.example', road({ forms: NAMES_ONLY }));
  deriveRoad(null, road(), [socks, socks4, http, https].map((proxy, i) => ({ userContextId: i + 1, proxy })), prefs);
  for (const forTheDoHServer of [false, true]) {
    assert.equal(newProxyInfoFor(socks, forTheDoHServer).args[FLAGS], CARRIES_COHERENT_UDP | RESOLVES_HOST, `socks ${forTheDoHServer}`);
    assert.equal(newProxyInfoFor(socks4, forTheDoHServer).args[FLAGS], 0, `socks4 ${forTheDoHServer}`);
    assert.equal(newProxyInfoFor(http, forTheDoHServer).args[FLAGS], ALWAYS_TUNNEL_VIA_PROXY, `http ${forTheDoHServer}`);
    assert.equal(newProxyInfoFor(https, forTheDoHServer).args[FLAGS], ALWAYS_TUNNEL_VIA_PROXY, `https ${forTheDoHServer}`);
  }
});

test('J4: an engine that cannot answer for a SOCKS record refuses the command before any pref is written; an engine that is missing refuses a SOCKS record and lets an http one through', () => {
  // A malformed entry (the engine throws), for the browser's proxy and for the proxy of a context, then a service that is not there.
  for (const [label, options] of [
    ['an engine that throws', { answer: () => { throw new Error('NS_ERROR_INVALID_ARG'); } }],
    ['an engine that is not there', { missing: true }],
  ]) {
    const { deriveRoad, prefs } = world(options);
    const socks = record('socks', 'a.example', road());
    assert.throws(() => deriveRoad(socks, socks.road, [], prefs), label.includes('throws') ? /NS_ERROR_INVALID_ARG/ : /nsIJugglerExitReflex is not there/, `${label}: the browser's proxy`);
    assert.throws(() => deriveRoad(null, road(), [{ userContextId: 4, proxy: socks }], prefs), () => true, `${label}: the proxy of a context`);
    assert.throws(() => deriveRoad(null, road(), [{ userContextId: 4, proxy: record('socks4', 'b.example', road()) }], prefs), () => true, `${label}: SOCKS4 too`);
    assert.deepEqual(prefs.log, [], `${label}: no pref written`);
    if (options.missing) {
      const http = record('http', 'c.example', road());
      deriveRoad(http, http.road, [], prefs);
      assert.equal(prefs.user.get(ROADS), '*=http,name,address,v4', 'an http record needs no answer of the engine');
    }
  }
});
