// Happy Eyeballs through the SOCKS5 proxy of the session is one decision, written once and read by five lines of Mozilla's files.
//
// Mozilla gives Happy Eyeballs to a request with no proxy only: nsHttpChannel::BeginConnect (canUseHappyEyeballs: `if (mProxyInfo) return false`),
// AltSvcMapping::GetConnectionInfo, AltSvcCache::UpdateAltServiceMapping and Http3FirstAltSvcMapping::GetConnectionInfo (`pref && !pi`) say so, and
// HappyEyeballsConnectionAttempt prefers IPv4 from the connectivity of this host. The SOCKS5 proxy of a context the session proxies leaves the name
// to the browser, which resolves it with the DoH of the session, so it has Happy Eyeballs as well, and it prefers IPv4 where the exit of the context has
// no IPv6. The decision is HappyEyeballsThroughTheSessionProxy (StealthConnectTarget.cpp), with the proxy, the attributes, the name and the TRR
// mode of a lookup; StealthHappyEyeballsThroughTheSessionProxy gives it the ones of a connection info, and the three functions the hooks call
// take it and add nothing of their own. The three hooks of Alt-Svc pass the proxy and the attributes the connection info is built from
// (StealthHappyEyeballsWithProxy: its TRR mode is the default one, where the rule of the lookup does not read the name), never the connection
// info itself. The preconnect of the request (StealthSpeculativeConnectionOfTheProxy) takes it through the same function as the request.
// The DoH server's own request (TRRServiceChannel.cpp) never reads it.
//
// Source guards (the behaviour is run in the gtest of the suite StealthConnectTarget: the truth table, the connection info of the Alt-Svc mappings,
// the preconnect and its hash key).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const HOOK = 'STEALTH-HOOK(network/doh)';
const HTTP = 'netwerk/protocol/http/';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

// How many times a line (exactly, as one whole line) is in a text.
const linesEqual = (text, line) => text.split('\n').filter(l => l === line).length;

const PREF = 'StaticPrefs::network_http_happy_eyeballs_enabled() && !pi';
const IN_ALTSVC = `               StealthHappyEyeballsWithProxy(pi, originAttributes, ${PREF}))  // ${HOOK}`;
const IN_UPDATE = `  if (StealthHappyEyeballsWithProxy(pi, originAttributes, ${PREF})) {  // ${HOOK}`;
const IN_CHANNEL = `    if (StealthProxyTurnsHappyEyeballsOff(mConnectionInfo, mProxyInfo)) {  // ${HOOK}`;
const IN_ATTEMPT = `             StealthPreferIPv4ForTheExit(mConnInfo, ShouldPreferIPv4DueToNoIPv6Connectivity())) {  // ${HOOK}`;

test('the five hook lines are the ones of the plan, Mozilla\'s expression unchanged inside our call, and each is where it belongs', () => {
  const channel = read(`${HTTP}nsHttpChannel.cpp`);
  assert.equal(linesEqual(channel, IN_CHANNEL), 1);
  assert.match(channel, /if \(!StaticPrefs::network_http_happy_eyeballs_enabled\(\)\) \{\n      return false;\n    \}\n\n    if \(LoadBeConservative\(\) \|\| \(mCaps & NS_HTTP_BE_CONSERVATIVE\)\) \{\n      return false;\n    \}\n\n    if \(StealthProxyTurnsHappyEyeballsOff\(mConnectionInfo, mProxyInfo\)\) \{  \/\/ STEALTH-HOOK\(network\/doh\)\n      return false;\n    \}\n/);

  const alt = read(`${HTTP}AlternateServices.cpp`);
  // Two lines of one text: AltSvcMapping::GetConnectionInfo and Http3FirstAltSvcMapping::GetConnectionInfo, each once in its function.
  assert.equal(linesEqual(alt, IN_ALTSVC), 2);
  for (const signature of ['void AltSvcMapping::GetConnectionInfo(', 'void Http3FirstAltSvcMapping::GetConnectionInfo(']) {
    const fn = body(alt, signature);
    assert.equal(linesEqual(fn, IN_ALTSVC), 1, signature);
    assert.match(fn, /\.SetHappyEyeballsEnabled\(\n {15}StealthHappyEyeballsWithProxy\(pi, originAttributes, StaticPrefs::network_http_happy_eyeballs_enabled\(\) && !pi\)\)  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  }
  assert.equal(linesEqual(alt, IN_UPDATE), 1);
  assert.equal(linesEqual(body(alt, 'void AltSvcCache::UpdateAltServiceMapping('), IN_UPDATE), 1);
  // No other place of the file reads the pref with Mozilla's `&& !pi`, and none reads the pref at all.
  assert.equal(alt.split('\n').filter(l => /happy_eyeballs_enabled\(\) && !pi/.test(l)).length, 3);
  assert.equal(alt.split('\n').filter(l => /happy_eyeballs_enabled/.test(l)).length, 3);
  for (const l of alt.split('\n').filter(l => /happy_eyeballs_enabled/.test(l))) assert.ok(l.includes('StealthHappyEyeballsWithProxy(pi, originAttributes, ') && l.includes(`// ${HOOK}`), l);
  // The hooks pass the parameters the connection info is built from, never the connection info: no line of the file gives `ci` to a function of ours.
  assert.deepEqual(alt.split('\n').filter(l => /\bStealth\w*\([^)]*\bci\b/.test(l)), []);

  const attempt = read(`${HTTP}HappyEyeballsConnectionAttempt.cpp`);
  assert.equal(linesEqual(attempt, IN_ATTEMPT), 1);
  assert.match(attempt, /\} else if \(!ent->PreferenceKnown\(\) &&\n {13}StealthPreferIPv4ForTheExit\(mConnInfo, ShouldPreferIPv4DueToNoIPv6Connectivity\(\)\)\) \{  \/\/ STEALTH-HOOK\(network\/doh\)\n {4}ipPref = happy_eyeballs::IpPreference::DualStackPreferV4;/);
  assert.equal(attempt.match(/StealthPreferIPv4ForTheExit/g).length, 1);

  // Every file the hooks are in reaches the declaration through nsHttpConnectionInfo.h, which includes StealthConnectTarget.h (no include of ours is added).
  assert.match(read(`${HTTP}nsHttpConnectionInfo.h`), /#include "StealthConnectTarget\.h"  \/\/ STEALTH-HOOK\(network\/doh\)/);
  for (const file of ['nsHttpChannel.cpp', 'AlternateServices.cpp', 'HappyEyeballsConnectionAttempt.cpp'])
    assert.doesNotMatch(read(`${HTTP}${file}`), /#include "StealthConnectTarget\.h"/, file);
  assert.match(read(`${HTTP}AlternateServices.cpp`), /#include "nsHttpConnectionInfo\.h"/);
  assert.match(read(`${HTTP}HappyEyeballsConnectionAttempt.cpp`), /#include "nsHttpHandler\.h"/);
  assert.match(read(`${HTTP}nsHttpHandler.h`), /#include "nsHttpConnectionInfo\.h"/);
  assert.match(channel, /#include "nsHttpHandler\.h"/);
});

test('the request of the DoH server never reads the decision', () => {
  assert.doesNotMatch(read(`${HTTP}TRRServiceChannel.cpp`), /StealthHappyEyeballs|StealthProxyTurnsHappyEyeballsOff|StealthPreferIPv4ForTheExit/);
});

test('the decision reads the SOCKS5 type, the flag that leaves the name to the proxy and the one rule of the lookup, and no list of its own', () => {
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  // The decision is written once, with the proxy, the attributes, the name and the TRR mode; the form of a connection info gives it its own.
  const core = body(impl, 'static bool HappyEyeballsThroughTheSessionProxy(');
  assert.match(core, /^static bool HappyEyeballsThroughTheSessionProxy\(nsProxyInfo\* aProxy, const OriginAttributes& aAttrs, const nsACString& aOrigin,\n +nsIRequest::TRRMode aMode\) \{\n/);
  assert.match(core, /StealthIsSocks5\(aProxy\)/);
  // SOCKS5 and nothing else: the two type strings of SOCKS5, never SOCKS4 or HTTP.
  assert.match(body(read('netwerk/socket/StealthPcUdpProxy.cpp'), 'bool StealthIsSocks5('),
      /\{\n  return aProxyInfo->Type\(\) == kProxyType_SOCKS \|\| aProxyInfo->Type\(\) == kProxyType_SOCKS5;\n\}/);
  assert.match(core, /nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST/);
  assert.match(core, /SessionDoHResolves\(aOrigin, aAttrs, aMode\)/);
  const decision = body(impl, 'bool StealthHappyEyeballsThroughTheSessionProxy(');
  assert.match(decision, /^bool StealthHappyEyeballsThroughTheSessionProxy\(const nsHttpConnectionInfo\* aCi\) \{\n  return aCi && HappyEyeballsThroughTheSessionProxy\(aCi->ProxyInfo\(\), aCi->GetOriginAttributes\(\), aCi->GetOrigin\(\), aCi->GetTRRMode\(\)\);\n\}\n$/);
  // The list of the session is read once, in SessionDoHResolves: not here, and not in any other function of the four.
  for (const fn of [core, decision]) assert.doesNotMatch(fn, /StealthLookupGoesToSessionDoH|network_trr_stealth_roads|StealthContextHasProxy|network_http_happy_eyeballs_enabled/);
  assert.doesNotMatch(impl, /network_trr_stealth_roads/);
  assert.equal(impl.match(/StealthLookupGoesToSessionDoH\(/g).length, 1);
  assert.match(body(impl, 'static bool SessionDoHResolves('), /^static bool SessionDoHResolves\(const nsACString& aOrigin, const OriginAttributes& aAttrs, nsIRequest::TRRMode aMode\) \{\n  return StealthLookupGoesToSessionDoH\(aOrigin, aAttrs, nsIDNSService::GetFlagsFromTRRMode\(aMode\)\);\n\}\n$/);
  // Declared once, in the header, each with a comment above it.
  const header = read(`${HTTP}StealthConnectTarget.h`);
  for (const name of ['StealthHappyEyeballsThroughTheSessionProxy', 'StealthHappyEyeballsWithProxy', 'StealthProxyTurnsHappyEyeballsOff', 'StealthPreferIPv4ForTheExit']) {
    assert.equal(header.match(new RegExp(`\\b${name}\\(`, 'g')).length, 1, name);
    assert.match(header, new RegExp(`\\n//[^\\n]*\\n(?://[^\\n]*\\n)*bool ${name}\\(`), `${name} has a comment above it`);
  }
  assert.match(header, /bool StealthHappyEyeballsThroughTheSessionProxy\(const nsHttpConnectionInfo\* aCi\);/);
  assert.match(header, /bool StealthHappyEyeballsWithProxy\(nsProxyInfo\* aProxy, const OriginAttributes& aAttrs, bool aMozilla\);/);
  assert.match(header, /bool StealthProxyTurnsHappyEyeballsOff\(const nsHttpConnectionInfo\* aCi, nsIProxyInfo\* aMozilla\);/);
  assert.match(header, /bool StealthPreferIPv4ForTheExit\(const nsHttpConnectionInfo\* aCi, bool aMozilla\);/);
});

test('the three functions of the hooks call the decision and read nothing else of the state of the session', () => {
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  const SESSION = /IsSOCKS5|Flags\(\)|TRANSPARENT_PROXY|SessionDoHResolvesTheOriginOf|StealthLookupGoesToSessionDoH|network_trr_stealth_roads|StealthContextHasProxy|UsingHttpProxy|UsingConnect|ProxyInfo\(\)/;

  const withProxy = body(impl, 'bool StealthHappyEyeballsWithProxy(');
  assert.match(withProxy, /^bool StealthHappyEyeballsWithProxy\(nsProxyInfo\* aProxy, const OriginAttributes& aAttrs, bool aMozilla\) \{\n  return aMozilla \|\| \(StaticPrefs::network_http_happy_eyeballs_enabled\(\) &&\n +HappyEyeballsThroughTheSessionProxy\(aProxy, aAttrs, EmptyCString\(\), nsIRequest::TRR_DEFAULT_MODE\)\);\n\}\n$/);
  assert.doesNotMatch(withProxy, SESSION);

  const turnsOff = body(impl, 'bool StealthProxyTurnsHappyEyeballsOff(');
  assert.match(turnsOff, /^bool StealthProxyTurnsHappyEyeballsOff\(const nsHttpConnectionInfo\* aCi, nsIProxyInfo\* aMozilla\) \{\n  return aMozilla && !StealthHappyEyeballsThroughTheSessionProxy\(aCi\);\n\}\n$/);
  assert.doesNotMatch(turnsOff, SESSION);
  assert.doesNotMatch(turnsOff, /network_http_happy_eyeballs_enabled/);

  // The family of the exit comes from the declared exit of the context (StealthContextHasIPv6), never from the connectivity of this host.
  const prefer = body(impl, 'bool StealthPreferIPv4ForTheExit(');
  assert.match(prefer, /if \(StealthHappyEyeballsThroughTheSessionProxy\(aCi\)\) \{/);
  assert.match(prefer, /return !StealthContextHasIPv6\(aCi->GetOriginAttributes\(\)\.mUserContextId\);/);
  assert.match(prefer, /\n  return aMozilla;\n\}\n$/);
  assert.doesNotMatch(prefer, /IsSOCKS5|Flags\(\)|TRANSPARENT_PROXY|SessionDoHResolvesTheOriginOf|StealthLookupGoesToSessionDoH|network_trr_stealth_roads|network_http_happy_eyeballs_enabled|NetworkConnectivityService/);

  // The preconnect and the three Alt-Svc/channel hooks read the decision through these functions, and no other function of the file does.
  assert.equal(impl.match(/StealthHappyEyeballsThroughTheSessionProxy\(/g).length, 3, 'the definition and the two functions of the connection info');
  assert.equal(impl.match(/\bHappyEyeballsThroughTheSessionProxy\(/g).length, 3, 'the definition, the form of the connection info and the one of the Alt-Svc hooks');
  assert.equal(impl.match(/StealthHappyEyeballsWithProxy\(/g).length, 2, 'the definition and the preconnect');
});

test('the behaviour is run in the gtest of the suite StealthConnectTarget', () => {
  const gtest = read('netwerk/test/gtest/TestStealthConnectTarget.cpp');
  for (const name of [
    'TheConnectionInfoOfAnAltSvcMappingHasHappyEyeballsBehindTheSocks5ProxyOfTheSessionOnly',
    'ThePreconnectBehindTheSocks5ProxyOfTheSessionHasHappyEyeballsAndLeavesTheHttpsRecordToIt',
    'HappyEyeballsThroughAProxyIsOneDecisionTheSocks5ProxyOfTheSession',
    'ThePreconnectHasTheHashKeyOfTheRequestWithAndWithoutHappyEyeballs',
  ])
    assert.match(gtest, new RegExp(`TEST\\(StealthConnectTarget, ${name}\\)`), name);
});
