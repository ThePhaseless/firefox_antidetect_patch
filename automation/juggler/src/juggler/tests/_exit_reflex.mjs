// The engine's answer to "does the NAME of this road go to the proxy", for the tests that run SessionRoute.js on stubs.
//
// SessionRoute.js asks the engine (nsIJugglerExitReflex.nameGoesToTheProxy, the XPCOM face of StealthNameGoesToTheProxy in
// netwerk/base/StealthRoute.cpp) for the flag TRANSPARENT_PROXY_RESOLVES_HOST of every SOCKS record, and refuses the record when the
// engine cannot answer. A test that builds the proxy info of a SOCKS record therefore needs an engine: this is the one model of it,
// so no test carries a copy of the rule.
//
// Rule of this file (like _engine.mjs): the model applies the ENGINE'S rule with its source, and never decides anything the product
// code should decide. The rule is `StealthRouteFor(road, destination).mNameToProxy` (netwerk/base/StealthRoute.cpp:216-265) on the
// road of the entry, read as StealthRoadFrom reads `0=<entry>` (StealthRoute.cpp:20-135, 178-240):
//   - a malformed entry throws (NS_ERROR_INVALID_ARG in the XPCOM method): an entry with ';' or '=', an unknown, empty or repeated
//     token, more than one kind of proxy, or no family (v4 / v6:<address>), a bare `v6` and a `v6:` whose address is not an IPv6 address
//     of an exit (isAnExitAddress) included; `doh-none` (the outcome of the confirmation of the DoH of the road) is a word like the others;
//   - the direct line (no kind of proxy) answers false;
//   - a name (aTheDoHServer false): true when the road accepts no address, or accepts both forms and its DoH did not answer, for http and
//     socks5; SOCKS4 never (`address = socks4 || (aRoad.mAddress && !(aRoad.mDoHNone && aRoad.mName))`);
//   - the DoH server (aTheDoHServer true): true unless SOCKS4 or the road has `address` and `v4` (StealthRoute.cpp:260);
// and the sources of those values are the retail's: network.proxy.socks5_remote_dns true (StaticPrefList.yaml:16020), network.proxy.
// socks_remote_dns false (StaticPrefList.yaml:16027-16030), the CONNECT that names the origin (nsHttpConnection.cpp:2055-2067).

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

export const CONTRACT = '@mozilla.org/juggler/exit-reflex;1';

const KINDS = ['http', 'socks4', 'socks5'];
const WORDS = ['name', 'address', 'v4', 'udp', 'doh-none'];

// The address of `v6:<address>`: the rule of StealthRoadParseV6Address (netwerk/base/StealthRoute.cpp) on the addresses the tables of
// the tests use: an IPv6 address in text, which is not the unspecified address, the loopback nor an IPv4-mapped one. The whole rule
// is tested in the gtest of StealthRoute.cpp and, written in JS, in SessionRoute.js (assertRoad).
const isAnExitAddress = text =>
  /^[0-9a-fA-F:.]+$/.test(text) && text.includes(':') && !/^(::|::1|::ffff:[0-9a-fA-F:.]+)$/i.test(text);

// The road of one entry, or a throw for what StealthRoadFrom calls malformed.
function parseEntry(entry) {
  if (entry.includes(';') || entry.includes('='))
    throw new Error('NS_ERROR_INVALID_ARG: one entry, without its key');
  const road = { kind: null };
  const seen = new Set();
  for (const token of entry.split(',')) {
    if (KINDS.includes(token)) {
      if (road.kind)
        throw new Error('NS_ERROR_INVALID_ARG: two kinds of proxy');
      road.kind = token;
    } else if (WORDS.includes(token) && !seen.has(token)) {
      seen.add(token);
      road[token] = true;
    } else if (token.startsWith('v6:') && !seen.has('v6') && isAnExitAddress(token.slice(3))) {
      seen.add('v6');
      road.v6 = true;
    } else {
      throw new Error(`NS_ERROR_INVALID_ARG: the token '${token}'`);
    }
  }
  if (!road.v4 && !road.v6)
    throw new Error('NS_ERROR_INVALID_ARG: no family');
  return road;
}

// StealthNameGoesToTheProxy(entry, theDoHServer).
export function nameGoesToTheProxy(entry, theDoHServer) {
  const road = parseEntry(entry);
  if (!road.kind)
    return false;
  const socks4 = road.kind === 'socks4';
  if (theDoHServer)
    return !socks4 && !(road.address && road.v4);
  return !(socks4 || (road.address && !(road['doh-none'] && road.name)));
}

// The service of a test: `asked` is every question as [entry, theDoHServer]; `answer(entry, theDoHServer)` replaces the table when a test
// wants the engine to say something else (a throw, a fixed answer). `confirmed` is the userContextId of every confirmation of a DoH
// asked (nsIJugglerExitReflex.confirmTheDoHOfAContext); `confirm(userContextId)` is what the engine answers (true: confirmed or not
// applicable, false: the DoH did not answer; a promise a test settles is the wait of the engine), confirmed at once by default.
export function exitReflexService({ answer = nameGoesToTheProxy, confirm = () => true } = {}) {
  const asked = [];
  const confirmed = [];
  const service = {
    asked,
    confirmed,
    nameGoesToTheProxy(entry, theDoHServer) {
      asked.push([entry, theDoHServer]);
      return answer(entry, theDoHServer);
    },
    // The connection to the DoH server of a context: asked by the commands that give a context its road, nothing to answer.
    warmTheDoHOfAContext() {},
    // The confirmation of the DoH of a road, as the engine answers it: a promise, never rejected, true or false.
    confirmTheDoHOfAContext(userContextId) {
      confirmed.push(userContextId);
      return Promise.resolve(confirm(userContextId));
    },
  };
  return service;
}

// TrrPrefs.js as the engine loads it (roadEntry is the one writer of the entry text).
export function loadTrrPrefs() {
  const source = fs.readFileSync(path.join(JUGGLER, 'TrrPrefs.js'), 'utf8').replace(/^export /gm, '');
  const scope = { Services: { prefs: {} }, URL };
  vm.createContext(scope);
  vm.runInContext(source + '\n;globalThis.__names = { roadEntry };', scope, { filename: 'TrrPrefs.js' });
  return scope.__names;
}

// Gives the scope that SessionRoute.js runs in what it asks of the engine: the service of the exit reflex under its contract id, its
// interface, and the module of the roads. Returns the service (with `asked`). `missing` leaves the contract out, as a build with no
// WebRTC does. A scope whose ChromeUtils already has an importESModule keeps it (it serves TrrPrefs.js itself).
export function giveTheEngine(scope, { service = exitReflexService(), missing = false } = {}) {
  scope.Cc = { ...scope.Cc };
  if (!missing)
    scope.Cc[CONTRACT] = { getService: iface => {
      if (iface !== scope.Ci.nsIJugglerExitReflex)
        throw new Error('the service is asked for another interface');
      return service;
    } };
  scope.Ci = { ...scope.Ci, nsIJugglerExitReflex: { name: 'nsIJugglerExitReflex' } };
  if (!scope.ChromeUtils?.importESModule) {
    const trrPrefs = loadTrrPrefs();
    scope.ChromeUtils = { ...scope.ChromeUtils, importESModule: () => trrPrefs };
  }
  return service;
}
