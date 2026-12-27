// IPv6 is ONE fact, and it is the exit's: the fact of the context a connection belongs to.
//
// The core declares the host network in STEALTHFOX_WEBRTC_NETWORK (the launch's
// fact, read with the one parser nr_stealth_declared_has_ipv6); Juggler writes
// the road of every context that has a proxy, with the families of its exit
// (the v4 and v6 tokens of network.trr.stealth.roads).
// StealthContextHasIPv6 (StealthExitFamily.cpp) is the fact, and it is read where
// the retail Firefox receives the answer from the OS: the connect of a TCP socket,
// the bind of the UDP socket of HTTP/3 and the family of a DNS lookup. A pref
// (network.dns.disableIPv6) is not that fact: the Happy Eyeballs code ignores it
// and takes the IPv6 addresses from the ipv6hint of an HTTPS record, so a page
// went over IPv4 while HTTP/3 went over IPv6. Nothing writes the pref, and
// nsIOService has no hook for it.
//
// Source guards (the C++ is compiled and run by the candidate's gtest filter,
// suite StealthDeclaredNetwork): nothing of ours writes or reads the pref, the
// three readers of the fact are the three entries, and the accessor is the
// parser's own answer.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const NETWORK = 'dom/media/webrtc/transport/nr_stealth_network';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

const withoutComments = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

test('nothing writes network.dns.disableIPv6 (juggler, prefs files, the engine)', () => {
  const files = [
    'modules/libpref/init/StealthPrefs.js',
    'modules/libpref/init/StealthPrefList.yaml',
    'modules/libpref/init/all.js',
    'modules/libpref/greprefs.js',
    'browser/app/profile/firefox.js',
  ];
  for (const rel of files)
    assert.doesNotMatch(read(rel), /disableIPv6/, rel);
  const juggler = [];
  const walk = dir => {
    for (const entry of fs.readdirSync(path.join(TREE, dir), { withFileTypes: true })) {
      if (entry.name === 'tests') continue;
      const rel = dir + '/' + entry.name;
      if (entry.isDirectory()) walk(rel);
      else if (/\.(js|mjs|jsm|cpp|h)$/.test(entry.name)) juggler.push(rel);
    }
  };
  walk('juggler');
  for (const rel of juggler)
    assert.doesNotMatch(read(rel), /disableIPv6/, rel);
});

test('in the C++ sources outside tests no code of ours names the pref and nothing writes it', () => {
  const out = execFileSync('git', ['grep', '-lF', 'network.dns.disableIPv6', '--',
    '*.cpp', '*.h', '*.mm', '*.js', '*.mjs', '*.sys.mjs', '*.yaml', ':!*/test/*', ':!*/tests/*', ':!*test*.js'],
  { cwd: TREE, encoding: 'utf8' });
  // The declaration of the pref and the list of prefs the socket process follows: Mozilla's. The header of the lookups of the CONNECT names
  // it in a comment only (below): the lookups ask the families the prefetch of the channel asks, and that one leaves IPv6 out when the pref is on.
  assert.deepEqual(out.trim().split('\n').sort(), [
    'modules/libpref/init/StaticPrefList.yaml',
    'netwerk/base/nsIOService.cpp',
    'netwerk/protocol/http/StealthConnectTarget.h',
  ]);
  // A writer is a SetBool of THIS pref: its literal name, or a kPref variable, in a file that names the pref (the list just
  // asserted is every file that does). The SetBool(kPref, ...) of other prefs, in files that never name this one, are not writers.
  const writers = out.trim().split('\n')
    .filter(rel => /\.(cpp|h|mm)$/.test(rel) && /SetBool\(\s*(kPref|"network\.dns\.disableIPv6")/.test(read(rel)));
  assert.deepEqual(writers, []);
  // Nothing of ours reads the StaticPref to know the fact of the exit either: the DNS family, the connect and the UDP bind ask the fact of the exit.
  for (const rel of ['netwerk/base/StealthExitFamily.cpp', 'netwerk/base/StealthIPv6Literal.cpp', 'netwerk/dns/StealthSessionResolver.cpp'])
    assert.doesNotMatch(withoutComments(read(rel)), /network_dns_disableIPv6/, rel);
  // The one other reader of ours is the start of the lookups of the CONNECT, which hands the value to StealthConnectAsks as Mozilla's prefetch
  // of the channel reads it (nsHttpChannel.cpp:8588-8591), so that the CONNECT asks for the families the prefetch asked for. It is no fact of
  // the exit: the pref is never written (above) and the header names it in a comment only.
  const target = 'netwerk/protocol/http/StealthConnectTarget';
  assert.doesNotMatch(withoutComments(read(`${target}.h`)), /network_dns_disableIPv6|network\.dns\.disableIPv6/);
  const targetCode = withoutComments(read(`${target}.cpp`));
  assert.equal((targetCode.match(/network_dns_disableIPv6/g) || []).length, 1);
  assert.match(body(read(`${target}.cpp`), 'nsresult StealthConnectLookup::Start('), /StaticPrefs::network_http_happy_eyeballs_enabled\(\),\s+StaticPrefs::network_dns_disableIPv6\(\)\);/);
  assert.match(read('netwerk/protocol/http/nsHttpChannel.cpp'), /StaticPrefs::network_dns_disableIPv6\(\);/);
});

test('the accessor of the launch is the parser\'s own answer, with no second reading of the string', () => {
  const text = read(NETWORK + '.cpp');
  assert.match(text, /extern "C" int nr_stealth_declared_has_ipv6\(/);
  assert.match(read(NETWORK + '.h'), /int nr_stealth_declared_has_ipv6\(const char\* decl, int\* has\);/);
  // The fact of the launch calls it and reads nothing of the string itself.
  const impl = read('netwerk/base/StealthExitFamily.cpp');
  const launch = body(impl, 'bool StealthLaunchHasIPv6From(const char* aDeclaration) {');
  assert.match(launch, /nr_stealth_declared_has_ipv6\(aDeclaration, &has\)/);
  assert.doesNotMatch(launch, /strstr|strcmp|strchr|"v6"/);
  // Each fact has its one variable, read once: the IPv6 of the exit from the declared network, the IPv4 from its own, and no other
  // getenv in the file.
  assert.equal((impl.match(/getenv\("STEALTHFOX_WEBRTC_NETWORK"\)/g) || []).length, 1);
  assert.equal((impl.match(/getenv\("STEALTHFOX_EXIT_HAS_NO_IPV4"\)/g) || []).length, 1);
  assert.equal((impl.match(/getenv\(/g) || []).length, 2);
  // The IPv4 of the launch is the value of its own variable: the function reads no declaration of the network.
  const ipv4 = body(impl, 'bool StealthLaunchHasIPv4From(const char* aHasNoIPv4) {');
  assert.doesNotMatch(ipv4, /nr_stealth_declared|STEALTHFOX_WEBRTC_NETWORK/);
  assert.doesNotMatch(read(NETWORK + '.cpp') + read(NETWORK + '.h'), /nr_stealth_declared_has_ipv4/);
});

test('nsIOService has no hook of the declared network: the hook is gone with the pref it wrote', () => {
  const text = read('netwerk/base/nsIOService.cpp');
  assert.doesNotMatch(text, /StealthApplyDeclared|StealthIPv6Literal|nr_stealth_network/);
  assert.doesNotMatch(text, /STEALTH-HOOK\(fingerprint\/webrtc\/declared-network\)/);
  assert.match(text, /nsresult nsIOService::Init\(\) \{\n  SSLTokensCache::Init\(\);\n/);
  assert.doesNotMatch(read('netwerk/base/StealthIPv6Literal.cpp'), /XRE_IsParentProcess/);
});

test('the fact of the exit is read at the sockets, each by the context of its own, and by the resolver only to order the record of a lookup of the session, never to choose what a lookup asks', () => {
  // TCP: the friend of the transport reads the transport's user context.
  assert.match(read('netwerk/base/StealthIPv6Literal.cpp'), /StealthContextHasIPv6\(aTransport->mOriginAttributes\.mUserContextId\)/);
  // UDP: the connection's own attributes.
  assert.match(read('netwerk/base/StealthIPv6Literal.cpp'), /StealthContextHasIPv6\(info->GetOriginAttributes\(\)\.mUserContextId\)/);
  // DNS: a lookup asks for the family its caller gave (retail: A and AAAA). The function the two hooks call takes and returns flags
  // only; the function that narrowed the family does not exist.
  const dns = read('netwerk/dns/StealthSessionResolver.cpp');
  const apply = body(dns, 'nsIDNSService::DNSFlags StealthFlagsFollowSession(');
  assert.doesNotMatch(apply, /StealthContextHasIPv6|StealthLookupFamily/);
  // The one reading of the fact in the resolver orders the record a lookup of the session finishes with, the IPv4 addresses first on
  // an exit with no IPv6, as the resolver of the OS of a retail on such a network orders its answer (RFC 6724). Source of this
  // expectation: the design of the pm, disegno-pm.md, «h3peer RIVISTO dal pm, alla nascita», point 1. Nowhere else in the file.
  const order = body(dns, 'already_AddRefed<AddrInfo> StealthSessionOrderOfTheExit(');
  assert.equal((withoutComments(order).match(/StealthContextHasIPv6\(/g) || []).length, 1);
  assert.match(order, /StealthExitFamilyFirst\(/);
  const dnsCode = withoutComments(dns.replace(order, '')).replace(/#include "StealthExitFamily\.h"\n/, '');
  assert.doesNotMatch(dnsCode, /StealthLookupFamily|StealthContextHasIPv6|StealthExitFamily/);
  assert.doesNotMatch(withoutComments(read('netwerk/dns/StealthSessionResolver.h')), /StealthLookupFamily|StealthContextHasIPv6/);
  assert.doesNotMatch(read('netwerk/dns/nsHostResolver.cpp'), /StealthLookupFamily|StealthContextHasIPv6/);
});

test('the gtests run the table of the fact, of the connect, of the UDP peer and of the lookup of a context without IPv6', () => {
  const lit = read('netwerk/test/gtest/TestStealthIPv6Literal.cpp');
  assert.match(lit, /TEST\(StealthDeclaredNetwork, TheConnectFailsWithTheRealErrorAndSendsNothing\)/);
  assert.match(lit, /TEST\(StealthDeclaredNetwork, AnHttp3PeerOnIPv6IsRefusedWhenTheExitHasNoIPv6\)/);
  const fact = read('netwerk/test/gtest/TestStealthExitFamily.cpp');
  assert.match(fact, /TEST\(StealthDeclaredNetwork, TheExitOfAContextIsTheProxysOrTheLaunchs\)/);
  const res = read('netwerk/test/gtest/TestStealthSessionResolver.cpp');
  assert.match(res, /TEST\(TestStealthSessionResolver, ALookupOfAContextWithoutIPv6IsDoHOnlyLikeAnyOther\)/);
  assert.doesNotMatch(res, /StealthLookupFamily|TheFamilyOfALookupIsTheExitsWhenItHasNoIPv6|TheHookGivesTheFamilyOfTheContextsExit/);
  // The candidate runs every suite of tools/gtest-suites.json, which the series' `check` holds to every suite the source defines.
});
