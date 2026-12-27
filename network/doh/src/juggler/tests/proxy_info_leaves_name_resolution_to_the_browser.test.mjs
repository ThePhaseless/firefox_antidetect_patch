// The proxy info of the session says "the proxy resolves the host" exactly where the engine says the name goes to the proxy, and nowhere else.
// Where the road of a proxy accepts addresses, names are resolved by Firefox itself (DNS over HTTPS through the session proxy, declared by
// the core) and the browser connects to the IP, as it does at home; there a TRANSPARENT_PROXY_RESOLVES_HOST proxy would make necko hand the
// proxy a name and skip its own lookup. Where the road does not (the proxy refuses addresses, or nothing was measured: the road the
// retail's own default fits), the retail sends the NAME to a SOCKS5 proxy (network.proxy.socks5_remote_dns is true, StaticPrefList.yaml:16020)
// and the proxy info says so. SOCKS4 sends the IPv4 address and nothing else (network.proxy.socks_remote_dns is false,
// StaticPrefList.yaml:16027-16030), and an http or https proxy is tunnelled by name by the CONNECT (nsHttpConnection.cpp:2055-2067) and takes
// no such flag.
//
// The answer is the ENGINE's (nsIJugglerExitReflex.nameGoesToTheProxy, one entry in, one boolean out; the test models it in
// _exit_reflex.mjs by the rule of StealthRouteFor, netwerk/base/StealthRoute.cpp:216-265). Juggler derives nothing from the type of the proxy
// or the family of the exit. The flag is on the proxy info of a SOCKS record, one for the pages and one for the DoH service channel
// (SessionRoute.newProxyInfoFor(proxy, forTheDoHServer)); the channel filter that picks between them is tested in
// the_doh_name_of_an_exit_without_ipv4_is_left_to_the_exit.test.mjs, and the whole table row by row in
// the_flag_of_each_proxy_info_comes_from_the_engines_answer.test.mjs.
//
// Cases of the file before the rewrite and where each went:
//   - 'a SOCKS proxy is built with no flags, an HTTP or HTTPS proxy with the tunnel flag only ...': the same, on the road that accepts addresses
//     (the expected values did not change; a road that sends the name has its own test below);
//   - 'the credentials still travel with a SOCKS endpoint only': unchanged;
//   - 'only the proxy info of the DoH name of an exit without IPv4 asks the proxy to resolve the host, and only for SOCKS': CHANGED, the flag is
//     on the proxy info of the pages too where the road sends the name, and SOCKS4 never has it (see the table in
//     'the flag is on a SOCKS record exactly when the engine says the name goes to the proxy');
//   - 'the proxy info of the DoH name is the same proxy with the one flag more, built once per record': 'the two proxy infos of a record ...';
//   - 'the flag ... is written in one place of juggler': 'the flag that leaves a name to the proxy is written in one place ...'.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { giveTheEngine, loadTrrPrefs } from './_exit_reflex.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'SessionRoute.js'), 'utf8');
// The constants of nsIProxyInfo, read from the IDL itself: the test follows the number Mozilla gives, not a copy of it.
const idl = fs.readFileSync(path.join(JUGGLER, '..', 'netwerk/base/nsIProxyInfo.idl'), 'utf8');
function constant(name) {
  const m = idl.match(new RegExp(`const\\s+unsigned\\s+(?:short|long)\\s+${name}\\s*=\\s*([^;]+);`));
  assert.ok(m, `${name} is declared in nsIProxyInfo.idl`);
  const shift = m[1].trim().match(/^1\s*<<\s*(\d+)$/);
  return shift ? 1 << Number(shift[1]) : Number(m[1].trim());
}
const TRANSPARENT_PROXY_RESOLVES_HOST = constant('TRANSPARENT_PROXY_RESOLVES_HOST');
const ALWAYS_TUNNEL_VIA_PROXY = constant('ALWAYS_TUNNEL_VIA_PROXY');
const CARRIES_COHERENT_UDP = constant('CARRIES_COHERENT_UDP');

const { roadEntry } = loadTrrPrefs();

// The road of a proxy, as the commands carry it: the forms all accepted unless `forms` says otherwise; the exit has IPv4 unless `v4` is
// false and IPv6 only when `v6` is true or it has no IPv4; the UDP of the exit is `whole` where the core said coherent.
const roadOf = (udp, { forms, v4, v6 } = {}) => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted', ...forms },
  exit: { v4: v4 !== false, v6: v6 === true || v4 === false ? '2001:db8::1' : null, udp: udp === 'coherent' ? 'whole' : 'none' },
});

// SessionRoute.js on a proxy service that records every proxy info it builds, with the engine; `service.asked` is what Juggler asked it.
function loadBoth(calls) {
  const code = source.replace(/^export function /gm, 'function ') +
      '\nthis.newProxyInfoFor = newProxyInfoFor;';
  const context = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { calls.push(args); return { args }; },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return { init() {}, update(b, n) { h.update(Buffer.from(b.slice(0, n))); }, finish() { return h.digest('latin1'); } };
      } },
    },
    Ci: { nsIProxyInfo: { TRANSPARENT_PROXY_RESOLVES_HOST, ALWAYS_TUNNEL_VIA_PROXY, CARRIES_COHERENT_UDP },
          nsICryptoHash: { SHA256: 3 } },
  };
  const service = giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return { newProxyInfoFor: context.newProxyInfoFor, service };
}
const load = calls => loadBoth(calls).newProxyInfoFor;

test('a SOCKS proxy on a road that accepts addresses is built with no flags, an HTTP or HTTPS proxy with the tunnel flag only, and none asks the proxy to resolve the host', () => {
  const calls = [];
  const { newProxyInfoFor, service } = loadBoth(calls);
  newProxyInfoFor({ type: 'socks', host: 'gw', port: 1080, username: 'u', password: 'p', road: roadOf() });
  newProxyInfoFor({ type: 'socks4', host: 'gw', port: 1080, road: roadOf() });
  newProxyInfoFor({ type: 'http', host: 'gw', port: 3128, road: roadOf() });
  newProxyInfoFor({ type: 'https', host: 'gw', port: 443, road: roadOf() });
  assert.equal(calls.length, 4);
  for (const args of calls) {
    assert.equal(args.length, 10, 'the signature of newProxyInfoWithAuth');
    assert.equal(args[7] & TRANSPARENT_PROXY_RESOLVES_HOST, 0, `${args[0]}: the proxy does not resolve the host`);
  }
  assert.deepEqual(calls.map((args) => [args[0], args[7]]),
      [['socks', 0], ['socks4', 0], ['http', ALWAYS_TUNNEL_VIA_PROXY], ['https', ALWAYS_TUNNEL_VIA_PROXY]], 'aFlags');
  assert.deepEqual(service.asked.map(([, forTheDoHServer]) => forTheDoHServer), [false, false], 'the engine is asked for the two SOCKS records, not for the others');
});

test('the credentials still travel with a SOCKS endpoint only', () => {
  const calls = [];
  const newProxyInfoFor = load(calls);
  newProxyInfoFor({ type: 'socks', host: 'gw', port: 1080, username: 'u', password: 'p', road: roadOf() });
  newProxyInfoFor({ type: 'http', host: 'gw', port: 3128, username: 'u', password: 'p', road: roadOf() });
  assert.deepEqual([calls[0][3], calls[0][4]], ['u', 'p']);
  assert.deepEqual([calls[1][3], calls[1][4]], ['', '']);
});

// The table: what the engine says for each road, and where the value comes from. `pages` and `doh` are the flag of the proxy info of the
// pages and of the DoH service channel. The retail's own behaviour is the source of every row (a SOCKS5 proxy gets the name, SOCKS4 the
// IPv4 address, an http proxy a CONNECT by name); the rule of the engine is StealthRouteFor (StealthRoute.cpp:239-262).
const NAMES_ONLY = { name: 'accepted', address: 'refused', port_80: 'accepted' };
const UNMEASURED = { name: 'unmeasured', address: 'unmeasured', port_80: 'unmeasured' };
const ROWS = [
  // type,   forms,        exit,           pages, doh,   source
  ['socks',  NAMES_ONLY,   {},             true,  true,  'StaticPrefList.yaml:16020 (socks5_remote_dns true); StealthRoute.cpp:245, :260'],
  ['socks',  UNMEASURED,   {},             true,  true,  'the road nothing was measured on takes the retail\'s default: the name (StealthRoute.cpp:119)'],
  ['socks',  {},           {},             false, false, 'a road with `address` and `v4`: the address of the record (StealthRoute.cpp:245, :260)'],
  ['socks',  {},           { v4: false },  false, true,  'the DoH server on an exit without IPv4 goes by name (StealthRoute.cpp:260); a page takes the address (:245)'],
  ['socks4', NAMES_ONLY,   {},             false, false, 'StaticPrefList.yaml:16027-16030 (socks_remote_dns false): SOCKS4 never receives a name'],
  ['socks4', {},           { v4: false },  false, false, 'StaticPrefList.yaml:16027-16030, and StealthRoute.cpp:260 (`!socks4`)'],
  ['http',   NAMES_ONLY,   {},             false, false, 'nsHttpConnection.cpp:2055-2067: the CONNECT names the origin; the proxy info takes the tunnel flag only'],
  ['https',  {},           { v4: false },  false, false, 'the same, an https proxy'],
];

test('the flag is on a SOCKS record exactly when the engine says the name goes to the proxy, for the pages and for the DoH service channel', () => {
  for (const [type, forms, exit, pages, doh, source] of ROWS) {
    const calls = [];
    const { newProxyInfoFor, service } = loadBoth(calls);
    const record = { type, host: 'gw', port: 1080, username: 'u', password: 'p', road: roadOf('coherent', { forms, ...exit }) };
    const forPages = newProxyInfoFor(record);
    const forDoH = newProxyInfoFor(record, true);
    const has = info => (info.args[7] & TRANSPARENT_PROXY_RESOLVES_HOST) !== 0;
    assert.equal(has(forPages), pages, `${type} ${JSON.stringify(forms)} ${JSON.stringify(exit)}: pages (${source})`);
    assert.equal(has(forDoH), doh, `${type} ${JSON.stringify(forms)} ${JSON.stringify(exit)}: DoH service channel (${source})`);
    if (type === 'http' || type === 'https') {
      assert.deepEqual(service.asked, [], `${type}: never asked`);
      assert.equal(forPages.args[7], ALWAYS_TUNNEL_VIA_PROXY, `${type}: the tunnel flag only`);
    } else {
      assert.deepEqual(service.asked, [[roadEntry(record, record.road), false], [roadEntry(record, record.road), true]],
          `${type}: asked once for each of the two, with the entry the roads pref carries for the record`);
    }
  }
});

test('negative control: what the proxy info did before the engine answered for the road (no flag but for the DoH name of an exit without IPv4, and then for SOCKS4 too) differs from the table', () => {
  // The rule of the code before this change, as the proxy info followed it: the pages' proxy info never had the flag; the one of the DoH name
  // had it for a SOCKS or SOCKS4 record whose exit had no IPv4.
  const old = ([type, , exit], theDoHServer) => (type === 'socks' || type === 'socks4') && theDoHServer && exit.v4 === false;
  const different = ROWS.filter(row => old(row, false) !== row[3] || old(row, true) !== row[4]).map(row => `${row[0]} ${JSON.stringify(row[1])} ${JSON.stringify(row[2])}`);
  assert.equal(different.length, 3, `the table tells the old rule apart on the three rows where it differs: ${JSON.stringify(different)}`);
  assert.ok(different.some(row => row.startsWith('socks ') && row.includes('"address":"refused"')), 'a SOCKS5 road that sends the name: the pages\' info has the flag now');
  assert.ok(different.some(row => row.startsWith('socks4 ')), 'SOCKS4 never has it, where the old rule flagged the DoH name of an exit without IPv4');
});

test('the two proxy infos of a record are the same proxy, with the one flag more where the engine says so, each built once', () => {
  for (const record of [
    { type: 'socks', host: 'gw', port: 1080, username: 'u', password: 'p', road: roadOf('coherent', { forms: NAMES_ONLY }) },
    { type: 'socks', host: 'gw', port: 1080, road: roadOf('none', { v4: false }) },
    { type: 'socks4', host: 'gw4', port: 1081, road: roadOf() },
    { type: 'http', host: 'gw', port: 3128, road: roadOf() },
  ]) {
    const calls = [];
    const newProxyInfoFor = load(calls);
    const pages = newProxyInfoFor(record);
    const doh = newProxyInfoFor(record, true);
    assert.equal(calls.length, 2, `${record.type}: one build for each`);
    assert.notEqual(pages, doh, `${record.type}: two objects`);
    assert.deepEqual(pages.args.slice(0, 7), doh.args.slice(0, 7), `${record.type}: endpoint, credentials, header, isolation key`);
    assert.deepEqual(pages.args.slice(8), doh.args.slice(8), `${record.type}: failover timeout and failover proxy`);
    assert.equal(doh.args[7] & ~TRANSPARENT_PROXY_RESOLVES_HOST, pages.args[7] & ~TRANSPARENT_PROXY_RESOLVES_HOST, `${record.type}: the same flags but the one`);
    assert.equal(newProxyInfoFor(record), pages, 'asked again: the same object');
    assert.equal(newProxyInfoFor(record, true), doh, 'asked again: the same object');
    assert.equal(calls.length, 2, 'nothing is built again');
  }
});

test('the flag that leaves a name to the proxy is written in one place of juggler: the function that asks the engine, for a SOCKS record', () => {
  const where = [];
  for (const file of fs.readdirSync(JUGGLER)) {
    if (!/\.(js|mjs|jsm)$/.test(file))
      continue;
    // Comments excluded: what the engine does is in the code.
    const text = fs.readFileSync(path.join(JUGGLER, file), 'utf8').replace(/\/\*[\s\S]*?\*\//g, m => m.replace(/[^\n]/g, ' '))
        .replace(/\/\/[^\n]*/g, m => ' '.repeat(m.length));
    for (const m of text.matchAll(/RESOLVES_HOST/g))
      where.push([file, text.slice(0, m.index).match(/\n/g)?.length + 1]);
  }
  assert.deepEqual(where.map(([file]) => file), ['SessionRoute.js'], 'no other file of juggler names it');
  const lines = source.split('\n');
  const from = lines.findIndex(line => /^function nameFlagFor\(/.test(line));
  const to = lines.findIndex((line, i) => i > from && /^}/.test(line));
  assert.ok(from >= 0 && to > from);
  assert.ok(where[0][1] - 1 > from && where[0][1] - 1 < to, 'inside nameFlagFor, and nowhere else of the file');
  const body = lines.slice(from, to).join('\n');
  assert.match(body, /if \(!PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS\.has\(proxy\.type\)\)\n\s+return 0;/, 'only for the SOCKS types: an http record never asks');
  assert.match(body, /\.nameGoesToTheProxy\(roadEntry\(proxy, proxy\.road, doh\), !!forTheDoHServer\)/, 'the answer is the engine\'s, for the entry roadEntry writes');
  assert.doesNotMatch(body, /\.road\.(forms|exit)|\.type ===|\.type ==|network\.trr/, 'nothing is derived from the road or the type of the proxy here');
  assert.match(source, /PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS = new Set\(\['socks', 'socks4'\]\)/);
  assert.doesNotMatch(source, /newProxyInfoForTheName|proxyLeavesNamesToTheExit|extraFlags/);
});
