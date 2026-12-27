// Behind an HTTP or HTTPS proxy the tunnel (CONNECT) goes to the address the browser resolved by DoH, as a SOCKS connection already
// does; the name stays in the SNI, the certificate check and the Host of the request inside the tunnel.
//
// Mozilla writes the name of the origin into a CONNECT in three places: the HTTP/1.1 request (nsHttpConnection::MakeConnectString),
// the HTTP/2 tunnel (Http2StreamTunnel::GenerateHeaders, ":authority") and the HTTP/3 tunnel (Http3StreamTunnel::TryActivating).
// The first two read the host from StealthConnectHost, which gives the literal the connection info holds, or Mozilla's own expression
// when it holds none, and the port from StealthConnectPort, which gives the port of the HTTPS record the connection info adopted (a tunnel
// of the session goes where a user at home connects) or Mozilla's own expression. The third is not hooked, and a test below says why: only a
// proxy of the type masque opens an HTTP/3 tunnel, and a session has none. The literal is put there before a CONNECT is written: the manager
// holds a transaction whose origin is a name where a connection is made for it, until the lookup is over. That is MakeNewConnection, and for
// an HTTP/2 proxy, which tunnels over a connection that already exists with no DnsAndConnectSocket of its own, the new tunnel in
// ProcessNewTransaction. A lookup serves one attempt (mJustResolved), and it is the DNS phase of the connection it opens.
//
// Source guards (the writer of the HTTP/1.1 request, the pure functions and the lookup run in the candidate's gtest filter,
// suite StealthConnectTarget).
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

// Every C++ file under netwerk, as [relative path, text].
function* sources(dir = 'netwerk') {
  for (const entry of fs.readdirSync(path.join(TREE, dir), { withFileTypes: true })) {
    const rel = `${dir}/${entry.name}`;
    if (entry.isDirectory()) yield* sources(rel);
    else if (/\.(cpp|h|cc|mm)$/.test(entry.name)) yield [rel, read(rel)];
  }
}

const OURS = new Set([`${HTTP}StealthConnectTarget.h`, `${HTTP}StealthConnectTarget.cpp`, 'netwerk/test/gtest/TestStealthConnectTarget.cpp']);

test('the CONNECT of HTTP/1.1 and of the HTTP/2 tunnel read their host from StealthConnectHost, and no other place does', () => {
  const calls = [];
  for (const [rel, text] of sources()) {
    if (OURS.has(rel)) continue;
    text.split('\n').forEach((line, i) => {
      if (/\bStealthConnectHost\(/.test(line)) calls.push([rel, line.trim()]);
    });
  }
  assert.deepEqual(calls.map(([rel]) => rel).sort(), [`${HTTP}Http2StreamTunnel.cpp`, `${HTTP}nsHttpConnection.cpp`]);
  for (const [rel, line] of calls) assert.ok(line.includes(HOOK), `the hook marker is on the line: ${rel}`);
  // The port is read in the same two places and no other.
  const portCalls = [];
  for (const [rel, text] of sources()) {
    if (OURS.has(rel)) continue;
    text.split('\n').forEach(line => {
      if (/\bStealthConnectPort\(/.test(line)) portCalls.push([rel, line.trim()]);
    });
  }
  assert.deepEqual(portCalls.map(([rel]) => rel).sort(), [`${HTTP}Http2StreamTunnel.cpp`, `${HTTP}nsHttpConnection.cpp`]);
  for (const [rel, line] of portCalls) assert.ok(line.includes(HOOK), `the hook marker is on the line: ${rel}`);

  // Mozilla's own expression sits unchanged inside our call; the one argument of ours in front is the first one the function has.
  const h1 = body(read(`${HTTP}nsHttpConnection.cpp`), 'nsresult nsHttpConnection::MakeConnectString(');
  assert.match(h1, /rv = nsHttpHandler::GenerateHostPort\(\s+nsDependentCString\(StealthConnectHost\(trans, trans->ConnectionInfo\(\)->Origin\(\)\)\),  \/\/ STEALTH-HOOK\(network\/doh\)\s+StealthConnectPort\(trans, trans->ConnectionInfo\(\)->OriginPort\(\)\), result\);  \/\/ STEALTH-HOOK\(network\/doh\)/);
  const h2 = body(read(`${HTTP}Http2StreamTunnel.cpp`), 'nsresult Http2StreamTunnel::GenerateHeaders(');
  assert.match(h2, /authorityHeader = StealthConnectHost\(this, mConnectionInfo->GetOrigin\(\)\);  \/\/ STEALTH-HOOK\(network\/doh\)\s+authorityHeader\.Append\(':'\);\s+authorityHeader\.AppendInt\(StealthConnectPort\(this, mConnectionInfo->OriginPort\(\)\)\);  \/\/ STEALTH-HOOK\(network\/doh\)/);
});

test('the SNI, the certificate name and the Host of the request are not touched: only the host and the port of the CONNECT change', () => {
  // The port of a CONNECT is the record's where the connection info adopted one (StealthConnectPort), and the HTTP/1.1 request still gets its Host header from the one string it wrote.
  const h1 = body(read(`${HTTP}nsHttpConnection.cpp`), 'nsresult nsHttpConnection::MakeConnectString(');
  assert.equal(h1.match(/StealthConnect/g).length, 2, 'the host and the port');
  assert.match(h1, /request->SetRequestURI\(result\);/);
  assert.match(h1, /rv = request->SetHeader\(nsHttp::Host, result\);/);
  // The origin of the connection info is read the same everywhere else, from Origin(): the TLS layer, the socket transport, the SNI.
  assert.equal(read(`${HTTP}nsHttpConnection.cpp`).match(/StealthConnect/g).length, 3, 'the include and the two calls');
  for (const rel of ['TLSTransportLayer.cpp', 'ConnectionEntry.cpp', 'nsHttpHandler.cpp', 'ConnectionEstablisher.cpp'])
    assert.doesNotMatch(read(HTTP + rel), /StealthConnect/, rel);
  // The transaction is Mozilla's, with no line of ours. The DNS phase (domainLookupStart/End) of a new connection behind a proxy is the lookup
  // of its CONNECT: StealthConnectDnsPhase, and nothing else of ours, writes it.
  for (const rel of ['nsHttpTransaction.cpp', 'nsHttpTransaction.h']) {
    assert.doesNotMatch(read(HTTP + rel), /STEALTH-HOOK|StealthConnect/, rel);
  }
  const target = read(`${HTTP}StealthConnectTarget.cpp`) + read(`${HTTP}StealthConnectTarget.h`);
  assert.doesNotMatch(target, /OriginDns|StealthConnectTiming|StealthConnectHoldTransaction/);
  // The times of a connect that a caller hands over are read for the cost of the tunnel, and for nothing else: that overload writes no timing of
  // a transaction, gives a connection opened for one who waited its connectStart and goes on to the phase.
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  const measured = body(impl, 'void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans, NullHttpTransaction* aNullTrans,');
  assert.deepEqual(measured.split('\n').slice(2, -2).map(l => l.trim()).filter(l => !l.startsWith('//')), [
    'const TimingStruct connect = aNullTrans ? aNullTrans->Timings() : aObserved;',
    'StealthTunnelCostRecordConnect(aTrans->ConnectionInfo(), connect.connectStart, connect.tcpConnectEnd);',
    'if (nsHttpConnectionInfo* ci = aTrans->ConnectionInfo()) {',
    'StartTheConnectionAtTheEndOfTheLookup(ci->StealthConnectLiteralOf(), aConn, aTrans, !!aNullTrans);',
    '}',
    'StealthConnectDnsPhase(aConn, aTrans);',
  ]);
  // connectStart is the end of the lookup, the moment the connection was decided, as Happy Eyeballs takes it at a user at home
  // (HappyEyeballsConnectionAttempt.cpp:591-592): the connection is given that value and no other, no clock is read, and the end of the lookup
  // is written by nothing else.
  const starts = body(impl, 'static void StartTheConnectionAtTheEndOfTheLookup(');
  assert.deepEqual(starts.match(/\bSet\w+\([^;]*;/g),
    ['SetConnectBootstrapTimings(aTarget.mLookupEnd, TimeStamp(), TimeStamp(), TimeStamp());']);
  assert.doesNotMatch(starts, /TimeStamp::Now|Timings\(\)|mLookupEnd = /);
  assert.equal(impl.match(/\bmLookupEnd = /g).length, 2, 'reset when the lookup starts, written when it ends');
  // Nothing after it writes the start again: the 200 of a tunnel made ahead only ends the connect phase.
  assert.doesNotMatch(read(`${HTTP}StealthTunnelSpeculation.cpp`), /SetConnectBootstrapTimings/);
  assert.equal(impl.match(/TimingStruct/g).length, 2, 'the parameter and the copy of it');
  assert.equal(read(`${HTTP}StealthConnectTarget.h`).match(/TimingStruct/g).length, 2, 'the forward declaration and the parameter');
  const phase = body(impl, 'void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans) {');
  assert.equal(target.split(phase).length, 2, 'the phase is defined once');
  assert.doesNotMatch(target.replace(phase, ''), /SetDomainLookup|SetDnsBootstrapTimings/);
  // It writes the two instants of the lookup and nothing else: no clock of its own, no name, no header of the request.
  assert.deepEqual(phase.match(/\bSet\w+\([^;]*;/g), [
    'SetDnsBootstrapTimings(target.mLookupStart, target.mLookupEnd);',
    'SetDomainLookupStart(target.mLookupStart, false);',
    'SetDomainLookupEnd(target.mLookupEnd, false);',
  ]);
  assert.doesNotMatch(phase, /TimeStamp::Now|mHost|Origin\(|Host\(/);
  // DnsAndConnectSocket.cpp does not read the literal: it decides the ban on local addresses (the socket to an HTTP or HTTPS
  // proxy is not refused for the address of the proxy) and gives a new connection the DNS phase of the lookup, after the timings of
  // the socket: the include, the one condition and the one call.
  const socket = read(`${HTTP}DnsAndConnectSocket.cpp`);
  assert.equal(socket.match(/StealthConnect/g).length, 3, 'the include, the condition and the DNS phase');
  assert.match(body(socket, 'nsresult DnsAndConnectSocket::TransportSetup::SetupConn('), /conn->BootstrapTimings\(nullTrans \? nullTrans->Timings\(\)\s+: dnsAndSock->mObservedTimings\);\s+StealthConnectDnsPhase\(conn, transaction, nullTrans, dnsAndSock->mObservedTimings\);  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  assert.match(socket, /\n#include "StealthConnectTarget\.h"  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  assert.ok(socket.includes('  if (StealthConnectDisablesRfc1918(dnsAndSock->mConnInfo, !dnsAndSock->Allow1918())) {  // STEALTH-HOOK(network/doh)\n    tmpFlags |= nsISocketTransport::DISABLE_RFC1918;'));
  // The plain-text request through an HTTP proxy takes the absolute form where the road does not accept the CONNECT to port 80 (no tunnel flag, SessionRoute.js tunnelFlagFor), and keeps its absolute URI; the channel does not take part.
  const channel = read(`${HTTP}nsHttpChannel.cpp`);
  assert.doesNotMatch(channel, /StealthConnect/);
  assert.match(channel, /mRequestHead\.SetPath\(\*requestURI\);[\s\S]{0,800}requestURI = &mSpec;/);
  assert.match(channel, /if \(mConnectionInfo->UsingConnect\(\) \|\| !mConnectionInfo->UsingHttpProxy\(\)\) \{\s+mRequestHead\.SetVersion\(gHttpHandler->HttpVersion\(\)\);/);
  // The way Mozilla chooses who resolves is not changed: an HTTP proxy still resolves for the transport, the lookup is ours alone.
  assert.doesNotMatch(read(`${HTTP}nsHttp.cpp`), /Stealth/);
  const sock = read(`${HTTP}DnsAndConnectSocket.cpp`);
  assert.match(sock, /mPrimaryTransport\.mHost = proxyInfo->Host\(\);/);
});

test('the connection manager holds a transaction whose CONNECT must name an address until the lookup is over', () => {
  const mgr = read(`${HTTP}nsHttpConnectionMgr.cpp`);
  assert.match(mgr, /#include "StealthConnectTarget\.h"  \/\/ STEALTH-HOOK\(network\/doh\)/);
  // The guard sits where a connection is made, after the limit on the connections and before the socket: a request that reuses a connection
  // never meets it, so it waits for no lookup and takes no DNS phase.
  const make = body(mgr, 'nsresult nsHttpConnectionMgr::MakeNewConnection(');
  assert.match(make, /if \(AtActiveConnectionLimit\(ent, trans->Caps\(\)\)\) \{\s+return NS_ERROR_NOT_AVAILABLE;\s+\}\s+if \(StealthConnectTargetPending\(this, trans, ent->mConnInfo\)\) return NS_ERROR_NOT_AVAILABLE;  \/\/ STEALTH-HOOK\(network\/doh\)\n\s+nsresult rv = ent->CreateDnsAndConnectSocket\(/);
  // The new tunnel of an HTTP/2 proxy makes no socket: it is held right before the tunnel is made, with no queue to stay in (the true).
  const pnt = body(mgr, 'nsresult nsHttpConnectionMgr::ProcessNewTransaction(nsHttpTransaction* trans) {');
  assert.match(pnt, /if \(atLimit\) \{[^}]*\} else \{\s+if \(StealthConnectTargetPending\(this, trans, ent->mConnInfo, true\)\) return NS_OK;  \/\/ STEALTH-HOOK\(network\/doh\)\n\s+RefPtr<HttpConnectionBase> newTunnel;\s+conn->CreateTunnelStream\(/);
  assert.equal(pnt.match(/StealthConnect/g).length, 1, 'no guard on the way in of a transaction');
  assert.equal(mgr.match(/StealthConnectTargetPending\(/g).length, 2);
  // A transaction dispatched on a connection of the entry takes the literal of the entry: its CONNECT, if it writes one, names it.
  assert.match(body(mgr, 'nsresult nsHttpConnectionMgr::DispatchTransaction('), /\n  StealthConnectCarryLiteral\(ent->mConnInfo, trans->ConnectionInfo\(\)\);  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  assert.equal(mgr.match(/StealthConnectCarryLiteral\(/g).length, 1);
  // The speculative connection is the other way to a CONNECT: it waits for the same lookup and is made again after it.
  const spec = body(mgr, 'void nsHttpConnectionMgr::DoSpeculativeConnectionInternal(');
  assert.match(spec, /SpeculativeTransaction\* aTrans, bool aFetchHTTPSRR\) \{\n  if \(StealthConnectSpeculationPending\(this, aEnt, aTrans, aFetchHTTPSRR\)\) return;  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  assert.equal(mgr.match(/StealthConnectSpeculationPending\(/g).length, 1);
  assert.doesNotMatch(mgr, /StealthConnectSpeculationRefused/);
  // It is made again by the public entry Mozilla itself uses to repeat a speculative connection (after the HTTPS record, with the
  // same transaction): DoSpeculativeConnection, which reads the connection entry again and ends in DoSpeculativeConnectionInternal.
  assert.match(read(`${HTTP}SpeculativeTransaction.cpp`), /gHttpHandler->ConnMgr\(\)->DoSpeculativeConnection\(this, false\);/);
  assert.match(read(`${HTTP}nsHttpConnectionMgr.h`), /  void DoSpeculativeConnection\(SpeculativeTransaction\* aTrans,\s+bool aFetchHTTPSRR\);/);
  assert.match(mgr, /void nsHttpConnectionMgr::DoSpeculativeConnection\([\s\S]*?DoSpeculativeConnectionInternal\(ent, aTrans, aFetchHTTPSRR\);/);
  const pending = body(read(`${HTTP}StealthConnectTarget.cpp`), 'bool StealthConnectSpeculationPending(');
  assert.match(pending, /mgr->DoSpeculativeConnection\(trans, aFetchHTTPSRR\);/);
  assert.match(pending, /if \(NS_SUCCEEDED\(aStatus\)\) \{/);
  assert.ok(pending.trimEnd().endsWith('  return StealthConnectLiteralIsRefused(ci, aTrans->Allow1918().valueOr(false));\n}'));
  // Nothing else of the manager is hooked by this line of work.
  assert.equal(mgr.match(/StealthConnect/g).length, 5, 'the include, the three guards and the literal of the entry');
});

test('the lookup is the browser\'s own: the flags and the attributes of the connection, the resumed transaction goes through the manager again', () => {
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  // The lookups are the ones StealthConnectAsks gives (one, or one per family where the prefetch of the channel asks per family): each is
  // asked with the flags of its ask, the name the CONNECT names (the origin of the connection info, or the host of the record the connection info
  // adopted: StealthConnectNameOf) and the attributes of the connection info, and its own listener (StealthConnectAnswer).
  const start = body(impl, 'nsresult StealthConnectLookup::Start(uint32_t aCaps) {');
  assert.match(start, /StealthConnectAsks\(aCaps, mCi->GetIPv4Disabled\(\), mCi->GetIPv6Disabled\(\), StaticPrefs::network_http_happy_eyeballs_enabled\(\),\s+StaticPrefs::network_dns_disableIPv6\(\)\);/);
  assert.match(start, /AsyncResolveNative\(StealthConnectNameOf\(mCi\), nsIDNSService::RESOLVE_TYPE_DEFAULT, asks\[i\]\.mFlags, nullptr, answer,\s+GetCurrentSerialEventTarget\(\), mCi->GetOriginAttributes\(\)/);
  // Every ask has the flags of StealthConnectDnsFlags of the same arguments (the transaction caps, the families the connection info disables),
  // with the family of the lookup added: the one lookup of both families keeps them as they were.
  const asks = body(impl, 'nsTArray<StealthConnectAsk> StealthConnectAsks(');
  assert.match(asks, /const nsIDNSService::DNSFlags flags = StealthConnectDnsFlags\(aCaps, aIPv4Disabled, aIPv6Disabled\);/);
  assert.match(asks, /if \(!aPerFamily \|\| \(!ipv4 && !ipv6\)\) \{\s+asks\.AppendElement\(StealthConnectAsk\{flags, StealthConnectFamily::kBoth\}\);\s+return asks;/);
  assert.match(asks, /asks\.AppendElement\(StealthConnectAsk\{flags \| nsIDNSService::RESOLVE_DISABLE_IPV6, StealthConnectFamily::kIPv4\}\);/);
  assert.match(asks, /asks\.AppendElement\(StealthConnectAsk\{flags \| nsIDNSService::RESOLVE_DISABLE_IPV4, StealthConnectFamily::kIPv6\}\);/);
  const flags = body(impl, 'nsIDNSService::DNSFlags StealthConnectDnsFlags(');
  assert.match(flags, /RESOLVE_IGNORE_SOCKS_DNS/);
  assert.match(flags, /NS_HTTP_REFRESH_DNS[\s\S]*RESOLVE_BYPASS_CACHE/);
  assert.match(flags, /GetFlagsFromTRRMode\(NS_HTTP_TRR_MODE_FROM_FLAGS\(aCaps\)\)/);
  // The same flags as DnsAndConnectSocket::SetupDnsFlags (the line that gives a lookup of a host its TRR mode and ignores a SOCKS proxy).
  const sock = read(`${HTTP}DnsAndConnectSocket.cpp`);
  assert.match(sock, /GetFlagsFromTRRMode\(NS_HTTP_TRR_MODE_FROM_FLAGS\(mCaps\)\)/);
  assert.match(sock, /dnsFlags \|= nsIDNSService::RESOLVE_IGNORE_SOCKS_DNS;/);
  // The route of the connection is taken once, in Start, before the lookup is asked for: the road of the user context of the connection info
  // for its destination (StealthRouteOfConnection), kept for the answer even if the registry changes while the lookup runs.
  assert.match(start, /mRoute = StealthRouteOfConnection\(mCi\);[\s\S]*AsyncResolveNative\(/);
  assert.equal(impl.match(/mRoute = /g).length, 1, 'the route of the lookup is taken in one place');
  // The answer is the literal of the connection info; an answer without an address, or an error, settles nothing and the transaction ends.
  // The end of the hold is Finish, which Decide calls when StealthConnectHoldDecide says kGo or kFailed. It is NOT "every lookup ended": that
  // was the defect (a name with only an A record: the AAAA lookup ends only after a second question, TRRQuery.cpp:293-300, and the hold waited
  // for it, two rounds of a slow DoH, where Happy Eyeballs of Mozilla goes on with the A answer: the preferred family answered,
  // third_party/rust/happy-eyeballs/src/lib.rs:1962-1986 (move_on_without_timeout, :1936-2000), or the resolution delay passed since the
  // first completion, lib.rs:1232-1250 and :2003-2028). OnAnswer notes the instant the lookup ended and asks Decide; the running lookups
  // are not cancelled (Finish), their late end is dropped by mFinished.
  const done = body(impl, 'void StealthConnectLookup::Finish() {');
  const answer = body(impl, 'void StealthConnectLookup::OnAnswer(');
  assert.match(answer, /pending\.mEndedAt = TimeStamp::Now\(\);/);
  assert.match(answer, /Decide\(\);\n\}\n$/);
  assert.doesNotMatch(answer, /Finish\(\)/);
  const decide = body(impl, 'void StealthConnectLookup::Decide() {');
  assert.match(decide, /StealthConnectHoldDecide\(lookups, mCount, TimeStamp::Now\(\), StealthConnectResolutionDelayMs\(\)\)/);
  assert.match(decide, /case StealthConnectHoldVerdict::kTimer: \{[\s\S]*NS_NewTimerWithCallback\([\s\S]*\[self\]\(nsITimer\*\) \{ self->Decide\(\); \},\s+decision\.mTimerMs,\s+nsITimer::TYPE_ONE_SHOT,[\s\S]*GetCurrentSerialEventTarget\(\)\);/);
  assert.match(decide, /case StealthConnectHoldVerdict::kGo:\s+case StealthConnectHoldVerdict::kFailed:\s+Finish\(\);/);
  // The delay is the one of Happy Eyeballs of Mozilla, read from its pref with the same max(10, ...) as its glue
  // (happy_eyeballs_glue/src/lib.rs:98-101), and the preferred family is the one of the exit of the route (the families of the road), as
  // StealthPreferIPv4ForTheExit gives it to the attempt (HappyEyeballsConnectionAttempt.cpp:182-192), never the connectivity of this host.
  assert.match(body(impl, 'uint32_t StealthConnectResolutionDelayMs() {'), /std::max<uint32_t>\(10, StaticPrefs::network_http_happy_eyeballs_resolution_delay\(\)\)/);
  assert.match(start, /mRoute\.mFamilyV6 \? StealthConnectFamily::kIPv6 : StealthConnectFamily::kIPv4;/);
  // Finish stops the timer and leaves the running lookups to the prefetch of the channel: it cancels none of them.
  assert.match(done, /if \(mTimer\) \{\s+mTimer->Cancel\(\);\s+mTimer = nullptr;\s+\}/);
  assert.doesNotMatch(done, /Cancel\(NS_ERROR_ABORT\)/);
  // The address is the first of the records, in their order, of a family the road of the connection gives (mAddressV4 and mAddressV6 of the route
  // taken at the start); where the road sends the name to the proxy the answer is not used and the CONNECT names the origin. The answer reads
  // nothing else: no road, no registry, no exit family of its own. The gtest runs it on records of both families.
  assert.match(done, /if \(NS_SUCCEEDED\(rv\) && !mRoute\.mNameToProxy\) \{/);
  assert.match(done, /ChooseConnectAddress\(records, mRoute\.mAddressV4, mRoute\.mAddressV6, host\)/);
  assert.doesNotMatch(done, /StealthRouteOfConnection|StealthRoadOf|StealthContextHas|GetOriginAttributes/);
  assert.doesNotMatch(answer, /StealthRouteOfConnection|StealthRoadOf|StealthContextHas|GetOriginAttributes/);
  // The route of a connection is read with the user context of its connection info: the road of that context in the registry, and with no road
  // (or a malformed registry) the families of the exit of the context (StealthContextHasIPv4 and StealthContextHasIPv6). The families of the route
  // are those of its road (StealthRouteFor).
  const route = body(impl, 'StealthRoute StealthRouteOfConnection(');
  // The registry is read in one function, RouteOfContext, which the route of a connection and the route of a channel that has not made its
  // connection info yet both call (the doh-none token is read from the route in both): the road of the context, and with no road the families.
  assert.match(route, /return RouteOfContext\(aCi->GetOriginAttributes\(\)\.mUserContextId, destination, aCi->ProxyInfo\(\)\);/);
  const ofContext = body(impl, 'static StealthRoute RouteOfContext(');
  assert.match(ofContext, /StealthRoadOf\(aContextId, nullptr, &malformed\);\s+if \(found\) \{\s+return StealthRouteFor\(\*found, aDestination\);/);
  assert.match(ofContext, /road\.mV4 = StealthContextHasIPv4\(aContextId\);\s+road\.mV6 = StealthContextHasIPv6\(aContextId\);/);
  assert.equal(impl.match(/StealthRoadOf\(/g).length, 1, 'the registry of the roads is read in one place for a request');
  const routeFor = body(read('netwerk/base/StealthRoute.cpp'), 'StealthRoute StealthRouteFor(');
  assert.match(routeFor, /route\.mAddressV4 = [^;]*aRoad\.mV4;/);
  assert.match(routeFor, /route\.mAddressV6 = [^;]*aRoad\.mV6;/);
  const choose = body(impl, 'nsresult ChooseConnectAddress(');
  // The rule is not here: ChooseConnectAddress takes the address by StealthNextAddrOfTheExit, which the UDP peer of HTTP/3 uses too, and
  // gives the refusal as it is and any other failure as a name that does not resolve. It is made for each record of the lookups, in their
  // order: a record that is refused is noted and the next one is tried, a record that fails otherwise is passed over, and when no record gave an
  // address the refusal is the answer if any record was refused, and a name that does not resolve otherwise.
  assert.match(choose, /StealthNextAddrOfTheExit\(record\.get\(\), 0, aExitHasIPv4, aExitHasIPv6, &addr\)/);
  assert.match(choose, /if \(rv == NS_ERROR_CONNECTION_REFUSED\) \{\s+refused = true;\s+continue;\s+\}/);
  assert.match(choose, /if \(NS_FAILED\(rv\)\) \{\s+continue;\s+\}/);
  assert.match(choose, /return refused \? NS_ERROR_CONNECTION_REFUSED : NS_ERROR_UNKNOWN_HOST;\n\}\n$/);
  assert.match(choose, /addr\.ToStringBuffer\(buf, sizeof\(buf\)\)/);
  // The rule itself: the record is walked with GetNextAddr (the order and the iteration of Mozilla), the first address of a family the exit
  // has is the one, and a record that gave addresses and none of that family is the refusal.
  const family = read('netwerk/base/StealthExitFamily.cpp');
  const rule = body(family, 'nsresult StealthNextAddrOfTheExit(');
  assert.match(rule, /while \(NS_SUCCEEDED\(rv = aRecord->GetNextAddr\(aPort, &addr\)\)\)/);
  assert.match(rule, /if \(StealthExitHasFamilyOf\(addr, aExitHasIPv4, aExitHasIPv6\)\) \{\s+\*aAddr = addr;\s+return NS_OK;/);
  assert.match(rule, /return any \? NS_ERROR_CONNECTION_REFUSED : rv;/);
  assert.match(body(family, 'bool StealthExitHasFamilyOf('), /return \(aAddr\.raw\.family == AF_INET && aExitHasIPv4\) \|\|\s+\(aAddr\.raw\.family == AF_INET6 && aExitHasIPv6\);/);
  assert.match(done, /target\.mHost = host;\s+target\.mState = StealthConnectState::kDone;/);
  assert.match(done, /target\.mHost\.Truncate\(\);\s+target\.mState = StealthConnectState::kNone;/);
  const gate = body(impl, 'bool StealthConnectTargetPending(');
  // The end of the lookup answers a transaction through the manager again, and closes it when the manager cannot take it; the lookup
  // of a transaction ends there, with its answer or with the error of a lookup that could not start.
  const forManager = body(impl, 'static void FinishForManager(');
  assert.match(forManager, /StealthConnectFinishTransactions\(/);
  // One that the manager holds nowhere is given to it again, or closed. One in a pending queue stays there: the queue is processed, or the
  // manager cancels it with the error.
  assert.match(forManager, /if \(outOfQueue\.Contains\(static_cast<ARefBase\*>\(aTransaction\)\)\) \{\s+return mgr->ProcessNewTransaction\(aTransaction\);\s+\}\s+queued = true;\s+return NS_OK;/);
  assert.match(forManager, /if \(outOfQueue\.Contains\(static_cast<ARefBase\*>\(aTransaction\)\)\) \{\s+aTransaction->Close\(aError\);\s+\} else if \(!aTransaction->Connection\(\) && !aTransaction->IsDone\(\) && NS_SUCCEEDED\(aTransaction->Status\(\)\)\) \{\s+\(void\)mgr->CancelTransaction\(aTransaction, aError\);/);
  assert.match(forManager, /if \(queued\) \{\s+\(void\)mgr->ProcessPendingQ\(aCi\);/);
  // A lookup serves one attempt: its end sets the mark (and a settled literal), the guard of the attempt it unblocks takes it, what stays in
  // the queue loses it on the next event, and a literal carried to another connection info has none.
  assert.match(forManager, /NS_NewRunnableFunction\("StealthConnectMarkSpent", \[keep\] \{ keep->StealthConnectLiteralOf\(\)\.mJustResolved = false; \}\)/);
  assert.equal(impl.match(/mJustResolved = true;/g).length, 2, 'the settled literal and the answered lookup');
  assert.match(gate, /if \(target\.mState != StealthConnectState::kDone \|\| !target\.mJustResolved\) \{/);
  assert.match(gate, /\n  target\.mJustResolved = false;\n/);
  assert.match(body(impl, 'void StealthConnectCarryLiteral('), /StealthConnectSettle\(aTo, from\.mHost\);[\s\S]*aTo->StealthConnectLiteralOf\(\)\.mJustResolved = false;/);
  // The two instants of the DNS phase are those of the lookup: its start and its answer.
  assert.match(start, /mLookupStart = TimeStamp::Now\(\);[\s\S]*AsyncResolveNative\(/);
  assert.match(done, /target\.mLookupEnd = TimeStamp::Now\(\);/);
  // StealthConnectFinishTransactions is StealthConnectFinish for transactions: the same answer goes to the manager or closes it, and
  // nothing is stamped on the transaction.
  const forTransactions = body(impl, 'void StealthConnectFinishTransactions(');
  assert.match(forTransactions, /StealthConnectFinish\(/);
  assert.match(forTransactions, /return aProcess\(static_cast<nsHttpTransaction\*>\(aTransaction\)\);/);
  assert.match(forTransactions, /aClose\(static_cast<nsHttpTransaction\*>\(aTransaction\), aError\);/);
  const startLookup = body(impl, 'static void StartLookup(');
  assert.match(startLookup, /StealthConnectResolve\(aCi, aCaps, \[mgr, keep\]\(nsresult aStatus\) \{ FinishForManager\(mgr, keep, aStatus\); \}\);\n  if \(NS_FAILED\(rv\)\) \{\n    FinishForManager\(mgr, aCi, rv\);/);
  // Every transaction that meets the connection info during the lookup is held on its list, the first and the ones that come later;
  // the end of the lookup answers the whole list, once.
  // A transaction held is a StealthConnectHold, nothing more: its timings are Mozilla's.
  assert.match(gate, /kResolving\) \{[^}]*HoldOnce\(target, aTrans, aOutOfQueue\);\s+return true;/);
  assert.match(gate, /HoldOnce\(target, aTrans, aOutOfQueue\);\s+StartLookup\(aMgr, ci, aTrans->Caps\(\)\);\s+return true;/);
  // The manager asks again for a transaction that waits in the queue: it is on the list once.
  assert.match(body(impl, 'static void HoldOnce('), /if \(one\.mTransaction\.get\(\) == static_cast<ARefBase\*>\(aTrans\)\) \{\s+return;\s+\}\s+\}\s+StealthConnectHold\(aTarget, aTrans, aOutOfQueue\);/);
  assert.match(body(impl, 'size_t StealthConnectHold('), /aTarget\.mHeld\.AppendElement\(StealthConnectHeld\{RefPtr<ARefBase>\(aTrans\), nullptr, aOutOfQueue\}\);\s+return aTarget\.mHeld\.Length\(\);/);
  const finish = body(impl, 'void StealthConnectFinish(');
  assert.match(finish, /nsTArray<StealthConnectHeld> held = std::move\(aCi->StealthConnectLiteralOf\(\)\.mHeld\);/);
  // A lookup with no answer on a road that tells the proxy the name does not close the transactions: the connection info is settled with an
  // empty literal (the CONNECT names the origin) before any is resumed, so a resumed transaction finds it settled and is not held again; every
  // other road closes with the error of the lookup. The held speculative connections get the same answer as the transactions: where the lookup fails for good they drop, and a
  // held fallback connection is given its callback.
  // Which failures go on by name: a road that tells the proxy the name, or an HTTP road that also sends it when the lookup had no
  // answer (never a name the server said does not exist, never a family the road lacks).
  assert.match(finish, /const auto takesTheName = \[aCi, aStatus\]\(\) \{\s+const StealthRoute route = StealthRouteOfConnection\(aCi\);\s+return route\.mNameToProxy \|\| \(route\.mNameFallback && aStatus == NS_ERROR_UNKNOWN_HOST\);\s+\};/);
  assert.match(finish, /nsresult forTransactions = aStatus;\s+if \(NS_FAILED\(aStatus\) && aCi->StealthConnectLiteralOf\(\)\.mState != StealthConnectState::kDone &&\s+takesTheName\(\)\) \{\s+StealthConnectSettle\(aCi, EmptyCString\(\)\);\s+forTransactions = NS_OK;\s+\}/);
  const settleAt = finish.indexOf('StealthConnectSettle(aCi, EmptyCString())');
  assert.ok(settleAt >= 0);
  // What comes before the settle only writes down who waited: no transaction is resumed or closed there and no speculative connection answered.
  assert.doesNotMatch(finish.slice(0, settleAt), /aResume\(|aClose\(|mSpeculative\(/, 'settled before any is resumed');
  assert.match(finish.slice(settleAt), /for \(const StealthConnectHeld& one : held\) \{\s+if \(!one\.mTransaction\) \{\s+one\.mSpeculative\(forTransactions\);/,
    'the loop that resumes them comes after it');
  assert.match(finish, /if \(NS_FAILED\(forTransactions\)\) \{\s+aClose\(one\.mTransaction, forTransactions\);\s+continue;/);
  // The transactions and the speculative connections wait on one list, and the end of the lookup gives each its answer in the order they
  // reached the guard (the socket thread of Mozilla runs its events in that order): the two hold functions append to the same list, and the
  // end takes it once, before it resumes any.
  assert.match(finish, /for \(const StealthConnectHeld& one : held\) \{\s+if \(!one\.mTransaction\) \{\s+one\.mSpeculative\(forTransactions\);\s+continue;/);
  assert.doesNotMatch(finish, /mSpeculative\.|mWaiters/);
  assert.match(body(impl, 'bool StealthConnectHoldSpeculation('), /target\.mHeld\.AppendElement\(StealthConnectHeld\{nullptr, std::move\(aResume\)\}\);/);
  assert.doesNotMatch(read(`${HTTP}StealthConnectTarget.h`), /mWaiters|nsTArray<std::function<void\(nsresult\)>> mSpeculative/);
  // A speculative connection waits for the lookup on every road, also one that sends the name: the guard does not read the road.
  assert.doesNotMatch(body(impl, 'bool StealthConnectHoldSpeculation('), /mNameToProxy/);
  // A held fallback connection whose lookup fails is given its callback, as Mozilla's own code gives it when the connection cannot be made.
  assert.match(body(impl, 'bool StealthConnectSpeculationPending('), /if \(trans->IsForFallback\(\)\) \{\s+trans->InvokeCallback\(\);\s+\}/);
  // The flag that judges an address is not given where the socket has none: a SOCKS proxy that is sent the name.
  assert.match(body(impl, 'bool StealthConnectDisablesRfc1918('), /proxy->IsSOCKS\(\) && \(proxy->Flags\(\) & nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST\)/);
  // A cancelled transaction is dropped by the manager's own check, at the first lines of ProcessNewTransaction.
  assert.match(read(`${HTTP}nsHttpConnectionMgr.cpp`), /if \(NS_FAILED\(trans->Status\(\)\)\) \{\s+LOG\(\("  transaction was canceled\.\.\. dropping event!\\n"\)\);\s+return NS_OK;/);
  // A transaction already cancelled is left to the manager, which drops it.
  assert.match(gate, /NS_FAILED\(aTrans->Status\(\)\)/);
  // The lookup never reads a host from the machine: it is the DNS service of the process, whose resolver hook follows the context.
  assert.doesNotMatch(impl, /getaddrinfo|PR_GetHostByName|PR_GetAddrInfoByName|GetAddrInfo/);
});

test('the DoH server is not resolved by DoH: its CONNECT goes to the bootstrap address, or names the server as before', () => {
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  const gate = body(impl, 'bool StealthConnectTargetPending(');
  const trr = gate.indexOf('ci->GetIsTrrServiceChannel()');
  const lookup = gate.indexOf('StartLookup(');
  assert.ok(trr > 0 && lookup > trr, 'the DoH server is settled before any lookup could be started');
  assert.match(gate, /if \(!ci->GetIsTrrServiceChannel\(\)\) \{\s+HoldOnce\(target, aTrans, aOutOfQueue\);\s+StartLookup\(aMgr, ci, aTrans->Caps\(\)\);\s+return true;\s+\}\s+(?:\/\/[^\n]*\n\s*)*StealthConnectSettleTrrServer\(ci\);\s+\}/);
  // From there on the gate holds nothing and starts nothing: it lets the transaction through.
  const settled = gate.slice(gate.indexOf('StealthConnectSettleTrrServer(ci);'));
  assert.doesNotMatch(settled, /return true|StartLookup|HoldOnce|StealthConnectHold\(/);
  assert.ok(settled.trimEnd().endsWith('  return false;\n}'));
  // The gate starts a lookup only through StartLookup, and the only other start is the speculative hold, after its own settling of the
  // DoH server: the state "resolving" (the branch that holds a transaction before this check) is never one of a DoH server's info.
  assert.equal(impl.match(/StealthConnectResolve\(/g).length, 3, 'the definition, StartLookup and the speculative hold');
  assert.doesNotMatch(gate, /StealthConnectResolve\(/);
  const settle = body(impl, 'bool StealthConnectSettleTrrServer(');
  assert.match(settle, /TRRService::Get\(\)/);
  assert.match(settle, /service->MaybeBootstrap\(aCi->GetOrigin\(\), bootstrap\)/);
  assert.doesNotMatch(settle, /StealthConnectResolve/);
  // The speculative connection of the service itself is made, with its literal settled the same way.
  const spec = body(impl, 'bool StealthConnectHoldSpeculation(');
  assert.match(spec, /if \(aCi->GetIsTrrServiceChannel\(\)\) \{[\s\S]*StealthConnectSettleTrrServer\(aCi\);\s+return false;/);
  // A speculative connection that needs the lookup resolves with the same function, flags and attributes as a transaction.
  assert.match(spec, /StealthConnectResolve\(aCi, aCaps, /);
  // The bootstrap address is the service's: TRRService::MaybeBootstrap compares the name with the host of network.trr.uri.
  const trrService = read('netwerk/dns/TRRService.cpp');
  assert.match(trrService, /bool TRRService::MaybeBootstrap\(const nsACString& aPossible,/);
  assert.match(trrService, /TRR_PREF\("bootstrapAddr"\)/);
});

test('the literal lives in the connection info, which is neither in the hash key nor in the IPC', () => {
  const header = read(`${HTTP}nsHttpConnectionInfo.h`);
  assert.match(header, /#include "StealthConnectTarget\.h"  \/\/ STEALTH-HOOK\(network\/doh\)/);
  assert.match(header, /  StealthConnectLiteral& StealthConnectLiteralOf\(\) \{ return mStealthConnectLiteral; \}  \/\/ STEALTH-HOOK\(network\/doh\)/);
  assert.match(header, /  StealthConnectLiteral mStealthConnectLiteral;  \/\/ STEALTH-HOOK\(network\/doh\)/);
  assert.match(header, /  void SetEchConfig\(const nsACString& aEchConfig\) \{ mEchConfig = StealthConnectEchConfig\(this, aEchConfig\); \}  \/\/ STEALTH-HOOK\(network\/doh\)/);
  assert.equal(header.match(/StealthConnect/g).length, 7, 'the include, the accessor, the member and the setter of the ECH configuration');
  // Not in the key (two transactions of one key share their connections whatever address each resolved), not copied by a clone or
  // by the serialization to the socket process: a connection info that did not pass the manager's guard has no literal.
  // The two lines in the cpp are the clone and the host the ban on local addresses tests. The clone: a transaction told to leave HTTP/2
  // replaces its connection info by a Mutate() clone after the guard (nsHttpTransaction::DisableSpdy), and the clone keeps a finished
  // lookup. The ban: HostIsLocalIPLiteral reads the origin of the site, never the host of the proxy.
  const infoCpp = read(`${HTTP}nsHttpConnectionInfo.cpp`);
  assert.equal(infoCpp.match(/StealthConnect/g).length, 2, 'the clone and the host of the ban');
  assert.ok(infoCpp.includes('  nsAutoCString host(StealthConnectSiteHost(this, ProxyHost() ? ProxyHost() : Origin()));  // STEALTH-HOOK(network/doh)\n'));
  assert.match(infoCpp, /clone->SetHappyEyeballsEnabled\(GetHappyEyeballsEnabled\(\)\);\n  StealthConnectCarryLiteral\(this, clone\);  \/\/ STEALTH-HOOK\(network\/doh\)\n\n  MOZ_ASSERT\(clone->Equals\(this\)\);/);
  assert.match(read(`${HTTP}nsHttpTransaction.cpp`), /mConnInfo = mConnInfo->Mutate\(\)\.SetNoSpdy\(true\)\.Finalize\(\);/);
  for (const rel of ['netwerk/protocol/http/PHttpTransaction.ipdl', 'netwerk/ipc/NeckoChannelParams.ipdlh', 'netwerk/protocol/http/PHttpConnectionMgr.ipdl'])
    if (fs.existsSync(path.join(TREE, rel))) assert.doesNotMatch(read(rel), /StealthConnect/, rel);
  // The type is not the enum of the IPv6 literal rule (StealthConnectTarget in namespace mozilla::net).
  assert.match(read('netwerk/base/StealthIPv6Literal.h'), /enum class StealthConnectTarget \{/);
  assert.doesNotMatch(read(`${HTTP}StealthConnectTarget.h`), /enum class StealthConnectTarget\b|struct StealthConnectTarget\b|class StealthConnectTarget\b/);
});

test('the build lists the source, and the gtest runs in a suite the candidate filter selects', () => {
  const hooked = read(`${HTTP}moz.build`).split('\n').filter(l => /^UNIFIED_SOURCES \+= .*# STEALTH-HOOK\(network\/doh\)$/.test(l)).join('\n');
  for (const name of ['StealthConnectTarget.cpp', 'StealthTunnelCost.cpp', 'StealthTunnelSpeculation.cpp'])
    assert.ok(hooked.includes(`"${name}"`), name);
  assert.match(read('netwerk/test/gtest/moz.build'), /include\("stealth\.build"\)/);
  assert.match(read('netwerk/test/gtest/stealth.build'), /SOURCES \+= \["TestStealthConnectTarget\.cpp"\]  # STEALTH-HOOK\(network\/doh\)/);
  assert.match(read('netwerk/test/gtest/stealth.build'), /SOURCES \+= \["TestStealthTunnelSpeculation\.cpp"\]  # STEALTH-HOOK\(network\/doh\)/);
  const test = read('netwerk/test/gtest/TestStealthConnectTarget.cpp');
  for (const name of ['OnlyANameThroughAnHttpOrHttpsProxyNeedsATarget', 'TheConnectNamesTheLiteralTheNameStaysEverywhereElse', 'AnIPv6LiteralIsBracketedInTheConnect',
    'TheLookupSettlesTheAddressOfTheName', 'EveryTransactionWaitingForTheLookupIsResumedOnce', 'ALookupThatFailsClosesEveryWaitingTransactionOnceWithItsError', 'TheEndOfTheLookupGivesEveryHeldTransactionBackToTheManagerOnce', 'ALookupThatFailsClosesTheHeldTransactionWithItsError', 'ATransactionToAnAlreadyResolvedNameIsNotHeld', 'TheConnectOfATunnelNamesAnAddressOfAFamilyTheExitHas', 'ACloneKeepsTheLiteralOfAFinishedLookupOnly', 'ANameThatDoesNotResolveSettlesNothing', 'TheDohServerGoesToTheBootstrapAddress', 'ASpeculativeTunnelToANameIsHeldForTheLookupAndRepeated',
    'ASpeculativeTunnelWhoseLookupFailsIsAnsweredWithTheError', 'ASpeculativeConnectionThatNeedsNoLiteralGoesOnAtOnce',
    'ASpeculativeConnectionOnARoadThatSendsTheNameIsHeldBesideATransactionAndBothGoOnWhenTheLookupFails', 'ASpeculativeConnectionOnARoadThatSendsTheNameIsHeldForTheLookupItStarts',
    'AFallbackConnectionOnARoadThatSendsTheNameIsHeldBesideTheLookupOfATransaction', 'AFallbackConnectionWhoseLookupFailsIsGivenItsCallbackAndAnOrdinaryOneDrops',
    'ASpeculativeSocketBehindASocksProxyThatSendsTheNameIsNotGivenTheFlagThatJudgesAnAddress', 'TheAuthorityOfEveryTunnelIsRfc3986ExceptTheHttp2OneOfAnUnreplacedOrigin',
    'TheHttp2AuthorityOfAnOriginWeDoNotReplaceIsMozillasString', 'TheAuthorityOfTheAddressWePutIsWhatNSGenerateHostPortWritesForTheSameHost'])
    assert.match(test, new RegExp(`TEST\\(StealthConnectTarget, ${name}\\)`), name);
  // The red case on the old code: with no literal the line is the name.
  assert.match(test, /CONNECT origin\.test:443 HTTP\//);
  assert.match(test, /CONNECT 203\.0\.113\.7:443 HTTP\//);
  assert.match(test, /CONNECT \[2001:db8::7\]:443 HTTP\//);
  // The candidate runs every suite of tools/gtest-suites.json, which the series' `check` holds to every suite the source defines.
});

test('the literal we resolved is written by NS_GenerateHostPort in the HTTP/2 tunnel, and an origin we do not replace is Mozilla\'s string, from the one hook line', () => {
  // The origin of a connection info never has brackets: the URL's host is read without them (nsStandardURL::Host drops "[" and "]"),
  // the channel builds the connection info from it, and NS_GenerateHostPort adds them wherever Mozilla writes a host and a port.
  const url = read('netwerk/base/nsStandardURL.h');
  assert.match(url, /if \(mSpec\.CharAt\(pos\) == '\[' && mSpec\.CharAt\(pos \+ len - 1\) == '\]'\) \{\s+pos\+\+;\s+len -= 2;/);
  assert.match(read('netwerk/base/nsStandardURL.cpp'), /nsStandardURL::GetAsciiHost\(nsACString& result\) \{\s+result = Host\(\);/);
  assert.match(read(`${HTTP}nsHttpChannel.cpp`), /rv = mURI->GetAsciiHost\(host\);/);
  assert.match(read('netwerk/base/nsNetUtil.cpp'), /if \(strchr\(host\.get\(\), ':'\)\) \{\s+\/\/ host is an IPv6 address literal and must be encapsulated in \[\]'s\s+hostLine\.Assign\('\['\);/);
  // Mozilla's HTTP/2 line joins the origin, ":" and the port with no brackets: the hook line is where the host is chosen. The literal we
  // resolved and put is written as an RFC 3986 authority host (brackets on an IPv6 address); an origin we do not replace is returned
  // unchanged, so the line is Mozilla's string, exactly as without the hook.
  const h2 = body(read(`${HTTP}Http2StreamTunnel.cpp`), 'nsresult Http2StreamTunnel::GenerateHeaders(');
  assert.match(h2, /authorityHeader = StealthConnectHost\(this, mConnectionInfo->GetOrigin\(\)\);  \/\/ STEALTH-HOOK\(network\/doh\)\s+authorityHeader\.Append\(':'\);/);
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  assert.match(body(impl, 'nsCString StealthConnectHost(Http2StreamTunnel* aStream, const nsACString& aOrigin) {'), /return StealthConnectAuthorityOf\(aStream->ConnectionInfo\(\), aOrigin\);/);
  const of = body(impl, 'nsCString StealthConnectAuthorityOf(');
  assert.match(of, /StealthConnectHostOf\(aCi, nullptr\)/);
  // With no literal resolved the origin comes back unchanged (no brackets added).
  assert.match(of, /if \(!host\) \{\s+return nsCString\(aOrigin\);/);
  // The literal we put is written by Mozilla's NS_GenerateHostPort, called as it is on the host with no port (the caller joins ":" and the
  // port): the writer of the HTTP/1.1 CONNECT line, which brackets an IPv6 address and drops its zone (asserted above). No copy of its
  // logic is kept here: no function of ours that brackets or cuts a zone, and no reading of the text in the function that calls it.
  assert.match(of, /NS_GenerateHostPort\(nsDependentCString\(host\), -1, authority\);\s+return authority;/);
  assert.doesNotMatch(of, /FindChar|Assign\('\['\)|Append\(']'\)/);
  assert.doesNotMatch(impl, /StealthConnectAuthorityHost/);
  assert.doesNotMatch(read(`${HTTP}StealthConnectTarget.h`), /StealthConnectAuthorityHost/);
  // Mozilla's function cuts the zone and refuses a host that starts with one, the two cases the gtest compares with our authority.
  assert.match(read('netwerk/base/nsNetUtil.cpp'), /if \(scopeIdPos == -1\) \{\s+hostLine\.Append\(host\);\s+\} else if \(scopeIdPos > 0\) \{\s+hostLine\.Append\(Substring\(host, 0, scopeIdPos\)\);\s+\} else \{\s+return NS_ERROR_MALFORMED_URI;/);
  // HTTP/1.1 gives the host to GenerateHostPort, which brackets it itself: it needs nothing more.
  assert.match(read(`${HTTP}nsHttpConnection.cpp`), /rv = nsHttpHandler::GenerateHostPort\(\s+nsDependentCString\(StealthConnectHost\(trans, /);
});


test('the preconnect through a proxy is Mozilla\'s speculative connect with the HTTPS record, kept off inside a tunnel that is not the session\'s and asked inside the session\'s as the channel asks', () => {
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  // The call is the one of nsHttpHandler::SpeculativeConnectInternal (it ticks the Wi-Fi and carries fetchHTTPSRR), no more the plain
  // SpeculativeConnect, which asks for no record. Happy Eyeballs is the request's: the connection info has it where the request has it (StealthHappyEyeballsWithProxy), and then it asks for no record.
  const through = body(impl, 'bool StealthSpeculativeThroughProxy(');
  assert.match(through, /\(void\)gHttpHandler->MaybeSpeculativeConnectWithHTTPSRR\(ci\.get\(\), aCallbacks, 0, StealthSpeculativeAsksForHTTPSRR\(ci\)\);/);
  assert.doesNotMatch(through, /gHttpHandler->SpeculativeConnect\(/);
  // The pref is read in three places of this file, each in its own function: the one that gives the connection info of a proxy of the session its
  // Happy Eyeballs (StealthHappyEyeballsWithProxy), and the two that read the pref the prefetch of the channel reads (nsHttpChannel.cpp:8583) to
  // ask for a name as the prefetch does: the lookups of the CONNECT (Start, per family) and the check of the CNAME of the HTTPS record
  // (StealthHttpsRecordChecksTheCname). The flag is set once, in the connection info of the preconnect, under the same decision (the one the
  // request has: the hook of nsHttpChannel).
  assert.equal(impl.match(/network_http_happy_eyeballs_enabled/g).length, 3);
  assert.match(body(impl, 'bool StealthHappyEyeballsWithProxy('), /network_http_happy_eyeballs_enabled\(\)/);
  assert.match(body(impl, 'nsresult StealthConnectLookup::Start('), /StaticPrefs::network_http_happy_eyeballs_enabled\(\)/);
  assert.match(body(impl, 'bool StealthHttpsRecordChecksTheCname('), /!StaticPrefs::network_http_happy_eyeballs_enabled\(\)/);
  assert.equal(impl.match(/SetHappyEyeballsEnabled\(true\)/g).length, 1);
  assert.match(body(impl, 'already_AddRefed<nsHttpConnectionInfo> StealthSpeculativeConnectionOfTheProxy('), /if \(StealthHappyEyeballsWithProxy\(ci->ProxyInfo\(\), ci->GetOriginAttributes\(\), false\)\) \{\n    ci = ci->Mutate\(\)\.SetHappyEyeballsEnabled\(true\)\.Finalize\(\);\n  \}\n  return ci\.forget\(\);\n\}\n$/);
  const handler = read(`${HTTP}nsHttpHandler.h`);
  assert.match(handler, /MaybeSpeculativeConnectWithHTTPSRR\(\s+nsHttpConnectionInfo\* ci, nsIInterfaceRequestor\* callbacks, uint32_t caps,\s+bool aFetchHTTPSRR\) \{\s+TickleWifi\(callbacks\);/);
  // The value: ECH on, as Mozilla\'s EchConfigEnabled, and no tunnel (the mirror of httpsRRAllowed of the channel, with its ledger marker),
  // or a tunnel where the browser resolves the origin with the DoH of the session: the rule is the one static function the strategy of the
  // speculative connection reads too, and the channel asks in the same tunnels (StealthChannelAsksForTheRecordInATunnel, below).
  const asks = body(impl, 'bool StealthSpeculativeAsksForHTTPSRR(');
  assert.match(asks, /STEALTH-MIRROR\(httpsrr-off-in-a-tunnel\) nsHttpChannel::BeginConnect, nsHttpChannel\.cpp at FIREFOX_159_0_RELEASE/);
  // The ECH condition is a copy of SpeculativeConnectInternal too, with its own row of the ledger.
  assert.match(asks, /STEALTH-MIRROR\(speculative-httpsrr-when-ech\) nsHttpHandler::SpeculativeConnectInternal, nsHttpHandler\.cpp at FIREFOX_159_0_RELEASE/);
  assert.match(asks, /return nsHttpHandler::EchConfigEnabled\(\) && !aCi->GetHappyEyeballsEnabled\(\) && \(!aCi->UsingConnect\(\) \|\| SessionTunnelAsksForHTTPSRR\(aCi\)\);/);
  assert.doesNotMatch(asks, /StealthLookupGoesToSessionDoH|NameIsLeftToTheHttpProxy/);
  // The condition it mirrors is in the channel: Mozilla\'s expression, unchanged, is the third argument of the one hook line, which keeps it
  // where it is true and adds the tunnels of the session (the line, its marker, and the name once in the file).
  const channel = read(`${HTTP}nsHttpChannel.cpp`);
  assert.match(channel, /dnsStrategy == nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN &&\n      StealthChannelAsksForTheRecordInATunnel\(this, mConnectionInfo, !mConnectionInfo->UsingConnect\(\)\) && canUseHTTPSRRonNetwork\(trrEnabled\) &&  \/\/ STEALTH-HOOK\(network\/doh\)\n      StaticPrefs::network_dns_use_https_rr_as_altsvc\(\);/);
  assert.equal(channel.match(/StealthChannelAsksForTheRecordInATunnel/g).length, 1);
  assert.ok(channel.includes(`      StealthChannelAsksForTheRecordInATunnel(this, mConnectionInfo, !mConnectionInfo->UsingConnect()) && canUseHTTPSRRonNetwork(trrEnabled) &&  // ${HOOK}\n`));
  assert.doesNotMatch(channel, /\n      !mConnectionInfo->UsingConnect\(\) && canUseHTTPSRRonNetwork/);
  // The decision: Mozilla\'s value or the channel resolves the origin, nothing else (no flag, no copy of UsingConnect), declared next to
  // StealthChannelResolvesTheOrigin and defined next to it.
  const ask = body(impl, 'bool StealthChannelAsksForTheRecordInATunnel(');
  assert.match(ask, /\n  return aMozillaAsks \|\| StealthChannelResolvesTheOrigin\(aChannel, aConnInfo\);\n\}\n$/);
  assert.equal(ask.match(/\breturn\b/g).length, 1);
  assert.doesNotMatch(ask, /UsingConnect|UsingHttpProxy|StealthLookupGoesToSessionDoH|Flag/);
  assert.match(ask, /HttpBaseChannel\.cpp:6752-6761/);
  assert.match(ask, /nsHttpChannel\.cpp:8256-8258/);
  // The record's host and port do move the CONNECT of a tunnel of the session (a user at home connects to the record's port): the comment says it
  // and no more says that the CONNECT always names the origin.
  assert.match(ask, /StealthConnectFollowsTheRecord, StealthConnectHostOf and StealthConnectPortOf/);
  assert.doesNotMatch(ask, /do not move the tunnel either|nsHttpConnection\.cpp:2068-2070/);
  assert.match(read('netwerk/ipc/StealthTRRContext.h'), /\nbool StealthChannelResolvesTheOrigin\(nsIChannel\* aChannel, const nsHttpConnectionInfo\* aConnInfo\);\n[\s\S]*\nbool StealthChannelAsksForTheRecordInATunnel\(nsIChannel\* aChannel, const nsHttpConnectionInfo\* aConnInfo, bool aMozillaAsks\);\n/);
  // The rule of the preconnect and of the strategy is written once, in a static function, and both read it.
  const shared = body(impl, 'static bool SessionDoHResolvesTheOriginOf(');
  assert.match(shared, /return aCi && !NameIsLeftToTheHttpProxy\(aCi\) &&\s+SessionDoHResolves\(aCi->GetOrigin\(\), aCi->GetOriginAttributes\(\), aCi->GetTRRMode\(\)\) &&\s+StealthRouteOfConnection\(aCi\)\.mBrowserResolvesTheOrigin;/);
  assert.match(body(impl, 'static bool SessionDoHResolves('), /return StealthLookupGoesToSessionDoH\(aOrigin, aAttrs, nsIDNSService::GetFlagsFromTRRMode\(aMode\)\);/);
  assert.equal(impl.match(/StealthLookupGoesToSessionDoH\(/g).length, 1, 'the lookup of a connection info is judged in one place');
  assert.equal(impl.match(/\bSessionDoHResolves\(/g).length, 3, 'the definition and its two readers: the rule of a connection info and the decision of Happy Eyeballs');
  assert.equal(impl.match(/SessionDoHResolvesTheOriginOf\(/g).length, 4, 'the definition and its three readers: the rule of the tunnel of the speculative connection, the check of the CNAME of the HTTPS record and the CONNECT that follows the HTTPS record of a tunnel of the session (StealthConnectFollowsTheRecord)');
  assert.match(body(impl, 'bool StealthConnectFollowsTheRecord('), /!aCi->GetRoutedHost\(\)\.IsEmpty\(\) &&\s+SessionDoHResolvesTheOriginOf\(aCi\);/);
  assert.match(body(impl, 'bool StealthHttpsRecordChecksTheCname('), /!SessionDoHResolvesTheOriginOf\(aCi\)/);
  // The speculative connection of a tunnel of the session asks for the HTTPS record where the retail browser at the exit asks: where the
  // browser resolves the origin and the origin is https (HTTPSRecordResolver.cpp:60-63 reads FirstHopSSL, which is EndToEndSSL at the exit).
  // One decision, read by the strategy of the connection manager and by the preconnect.
  assert.match(body(impl, 'static bool SessionTunnelAsksForHTTPSRR('), /return SessionDoHResolvesTheOriginOf\(aCi\) && aCi->EndToEndSSL\(\);/);
  assert.equal(impl.match(/SessionTunnelAsksForHTTPSRR\(/g).length, 3, 'the definition and its two readers');
  assert.match(read(`${HTTP}HTTPSRecordResolver.cpp`), /Only fetch HTTPS RR for https\.\n  if \(!mConnInfo->FirstHopSSL\(\)\) \{/);
  assert.match(read(`${HTTP}nsHttpConnectionInfo.h`), /bool FirstHopSSL\(\) const \{ return mEndToEndSSL \|\| mUsingHttpsProxy; \}/);
  // The proxy of the request turns Happy Eyeballs off unless it is the SOCKS5 proxy of the session: Mozilla's `mProxyInfo` is the second argument of the hook.
  assert.match(channel, /if \(StealthProxyTurnsHappyEyeballsOff\(mConnectionInfo, mProxyInfo\)\) \{  \/\/ STEALTH-HOOK\(network\/doh\)\n      return false;/);
  assert.match(read(`${HTTP}nsHttpHandler.cpp`), /bool nsHttpHandler::EchConfigEnabled\(bool aIsHttp3\) \{\s+if \(sParentalControlsEnabled\) \{\s+return false;\s+\}\s+if \(!aIsHttp3\) \{\s+return StaticPrefs::network_dns_echconfig_enabled\(\);/);
  // The behaviour is run in the gtest of the suite.
  const gtest = read('netwerk/test/gtest/TestStealthConnectTarget.cpp');
  for (const name of ['ThePreconnectThroughAProxyAsksForTheHttpsRecordAsMozillasSpeculativeConnectDoes', 'ThePreconnectInATunnelOfTheSessionAsksForTheHttpsRecordAndAnyOtherTunnelDoesNot', 'AChannelInATunnelOfTheSessionAsksForTheHttpsRecordAndMozillasValueIsNeverTakenAway'])
    assert.match(gtest, new RegExp(`TEST\\(StealthConnectTarget, ${name}\\)`), name);
});


test('the strategy of the DNS of the origin is the origin\'s where the lookup goes to the session\'s DoH, behind an HTTP or an HTTPS proxy only for a tunnel: two hook lines, one decision, one rule of the tunnel, Mozilla\'s helper untouched', () => {
  // The decision is StealthLookupGoesToSessionDoH (the list of the session, read once): no flag of the proxy info is read, and the helper
  // that gives a strategy for a type and a flag has no line of ours. Behind an HTTP or an HTTPS proxy the browser resolves the origin only for
  // a tunnel (CONNECT), which the connection info says (UsingConnect, born in nsHttpConnectionInfo::Init): the rule is written once, in a
  // static function of the file, and the channel and the speculative connection (and the preconnect) read it from there.
  assert.doesNotMatch(read(`${HTTP}nsHttp.cpp`), /Stealth/);
  const impl = read(`${HTTP}StealthConnectTarget.cpp`);
  const rule = body(impl, 'static bool NameIsLeftToTheHttpProxy(');
  assert.match(rule, /^static bool NameIsLeftToTheHttpProxy\(const nsHttpConnectionInfo\* aCi\) \{\n  return aCi->UsingHttpProxy\(\) && !aCi->UsingConnect\(\);\n\}\n$/);
  assert.equal(impl.match(/UsingHttpProxy\(\) && !\w+->UsingConnect\(\)/g).length, 1, 'the rule of the tunnel is written once');
  const channelFn = body(impl, 'bool StealthChannelResolvesTheOrigin(');
  assert.match(channelFn, /^bool StealthChannelResolvesTheOrigin\(nsIChannel\* aChannel, const nsHttpConnectionInfo\* aConnInfo\) \{/);
  // With the connection info the rule decides; with none (the channel has not chosen yet) an HTTP or an HTTPS proxy keeps Mozilla's value.
  assert.match(channelFn, /if \(aConnInfo\) \{\s+if \(NameIsLeftToTheHttpProxy\(aConnInfo\)\) \{\s+return false;\s+\}\s+\} else if \(proxy && \(proxy->IsHTTP\(\) \|\| \(proxy->IsHTTPS\(\) && !proxy->IsHttp3Proxy\(\)\)\)\) \{\s+return false;/);
  assert.match(channelFn, /do_QueryInterface\(aChannel\);\s+nsCOMPtr<nsIProxyInfo> proxyInfo;\s+if \(!proxied \|\| NS_FAILED\(proxied->GetProxyInfo\(getter_AddRefs\(proxyInfo\)\)\) \|\| !proxyInfo\) \{\s+return false;/);
  // The channel's lookup is decided in StealthChannelLookupGoesToSessionDoH (netwerk/dns/StealthRequestTRRMode.cpp), which the function calls.
  // ... and the road of the channel does not say the browser resolves nothing (the token doh-none of a road that sends the name).
  assert.match(channelFn, /nsCOMPtr<nsProxyInfo> proxy = do_QueryInterface\(proxyInfo\);/);
  assert.match(channelFn, /return StealthChannelLookupGoesToSessionDoH\(aChannel\) && RouteOfTheChannel\(aChannel, aConnInfo, proxy\.get\(\)\)\.mBrowserResolvesTheOrigin;/);
  const lookupFn = body(read('netwerk/dns/StealthRequestTRRMode.cpp'), 'bool StealthChannelLookupGoesToSessionDoH(nsIChannel* aChannel) {');
  assert.match(lookupFn, /uri->GetAsciiHost\(host\)/);
  assert.match(lookupFn, /StoragePrincipalHelper::GetOriginAttributesForNetworkState\(aChannel, attributes\)/);
  assert.match(lookupFn, /return StealthLookupGoesToSessionDoH\(host, attributes, nsIDNSService::GetFlagsFromTRRMode\(aChannel->GetTRRMode\(\)\)\);/);
  assert.doesNotMatch(channelFn, /TRANSPARENT_PROXY_RESOLVES_HOST|Flags\(\)/);
  assert.doesNotMatch(lookupFn, /TRANSPARENT_PROXY_RESOLVES_HOST|Flags\(\)/);
  const specFn = body(impl, 'nsIHttpChannelInternal::ProxyDNSStrategy StealthSpeculationDNSStrategy(');
  // The decision for a connection info is the static function the preconnect reads too (checked in the test of the preconnect above).
  assert.match(specFn, /if \(SessionTunnelAsksForHTTPSRR\(aCi\)\) \{/);
  assert.doesNotMatch(specFn, /StealthLookupGoesToSessionDoH|NameIsLeftToTheHttpProxy/);
  assert.match(specFn, /return nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;[\s\S]*return aStrategy;/);
  // The preconnect reads the same rule, not a copy of it.
  assert.match(impl, /!ci->ProxyInfo\(\) \|\| NameIsLeftToTheHttpProxy\(ci\)\) \{\s+return nullptr;/);
  assert.doesNotMatch(specFn, /ProxyFlag|TRANSPARENT_PROXY_RESOLVES_HOST/);
  // The declaration of the first is where the other functions of the file of the session\'s proxy context are (the header nsHttpChannel includes).
  assert.match(read('netwerk/ipc/StealthTRRContext.h'), /\nbool StealthChannelResolvesTheOrigin\(nsIChannel\* aChannel, const nsHttpConnectionInfo\* aConnInfo\);\n/);
  assert.match(read('netwerk/ipc/StealthTRRContext.h'), /namespace mozilla::net \{\n\nclass nsHttpConnectionInfo;\n/);
  // The two readers of the strategy that a hook reaches: the channel (nsHttpChannel.cpp, which the prefetch, the HTTPS-only upgrade and the
  // preconnect read through GetProxyDNSStrategy) and the connection manager. One line each, and no other line of Mozilla\'s code moves.
  const channel = read(`${HTTP}nsHttpChannel.cpp`);
  const compute = body(channel, 'nsHttpChannel::ComputeProxyDNSStrategy() {');
  assert.match(compute, /^nsHttpChannel::ComputeProxyDNSStrategy\(\) \{\n  if \(StealthChannelResolvesTheOrigin\(this, mConnectionInfo\)\) return nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;  \/\/ STEALTH-HOOK\(network\/doh\)\n  \/\/ When network_dns_force_use_https_rr is true/);
  assert.equal(channel.match(/StealthChannelResolvesTheOrigin/g).length, 1);
  assert.match(channel, /#include "mozilla\/net\/StealthTRRContext\.h"  \/\/ STEALTH-HOOK\(network\/doh\)/);
  const mgr = read(`${HTTP}nsHttpConnectionMgr.cpp`);
  assert.match(mgr, /ProxyDNSStrategy strategy = GetProxyDNSStrategyHelper\(\s+aEnt->mConnInfo->ProxyType\(\), aEnt->mConnInfo->ProxyFlag\(\)\);\n  strategy = StealthSpeculationDNSStrategy\(aEnt->mConnInfo, strategy\);  \/\/ STEALTH-HOOK\(network\/doh\)\n/);
  assert.equal(mgr.match(/StealthSpeculationDNSStrategy/g).length, 1);
  // The behaviour runs in the gtest of the suite, the strategy of a real channel in a context of the list and outside it.
  const test = read('netwerk/test/gtest/TestStealthConnectTarget.cpp');
  for (const name of ['TheDnsStrategyOfAProxyTheBrowserResolvesForIsTheOrigins', 'TheDnsStrategyOfAContextOutsideTheListStaysTheProxys', 'TheStrategyOfASpeculativeConnectionIsTheOriginsWhereTheLookupGoesToTheSessionsDoH', 'APlainTextRequestThroughAnHttpProxyLeavesTheNameToTheProxy'])
    assert.match(test, new RegExp(`TEST\\(StealthConnectTarget, ${name}\\)`), name);
});


test('the HTTP/3 tunnel is not hooked because no proxy of a session opens one: only a masque proxy does, and Juggler does not admit that type', () => {
  // (1) The one place that creates an Http3StreamTunnel is Http3Session::CreateTunnelStream, asked by HttpConnectionUDP::CreateTunnelStream for
  // a transaction that is not HTTP/3 (a CONNECT through the proxy), and by nothing else.
  const creators = [];
  const callers = [];
  for (const [rel, text] of sources()) {
    if (/new Http3StreamTunnel\(/.test(text)) creators.push(rel);
    if (/mHttp3Session->CreateTunnelStream\(trans, callbacks, mRtt, false\)/.test(text)) callers.push(rel);
  }
  assert.deepEqual(creators, [`${HTTP}Http3Session.cpp`]);
  assert.deepEqual(callers, [`${HTTP}HttpConnectionUDP.cpp`]);
  // (2) The manager reaches a connection of that kind for a CONNECT only for the connection info of an HTTP/3 proxy: the wildcard looks for
  // an HTTP/3 connection only when ci->IsHttp3ProxyConnection(), and the WebSocket path only when the entry is one.
  const mgr = read(`${HTTP}nsHttpConnectionMgr.cpp`);
  assert.match(mgr, /bool isHttp3Proxy = ci->IsHttp3ProxyConnection\(\);\s+RefPtr<HttpConnectionBase> conn =\s+GetH2orH3ActiveConn\(ent, isHttp3Proxy, !isHttp3Proxy\);/);
  assert.match(mgr, /if \(ent->IsHttp3ProxyConnection\(\)\) \{[\s\S]{0,3000}connUDP->CreateTunnelStream\(\s+trans, getter_AddRefs\(tunnelConn\), true\)/);
  // (3) That is true only for the proxy type "masque": the one assignment of mIsHttp3ProxyConnection, and IsHttp3Proxy of the proxy info.
  const info = read(`${HTTP}nsHttpConnectionInfo.cpp`);
  assert.equal(info.match(/mIsHttp3ProxyConnection =/g).length, 1);
  assert.match(info, /if \(mUsingHttpsProxy\) \{\s+mIsHttp3ProxyConnection = "masque"_ns\.Equals\(proxyInfo->Type\(\)\);/);
  assert.match(read('netwerk/base/nsProxyInfo.cpp'), /bool nsProxyInfo::IsHttp3Proxy\(\) \{ return mType == kProxyType_MASQUE; \}/);
  // (4) The proxy of a session is built by Juggler from proxy.type, and the protocol admits no masque for the browser or for a context.
  assert.match(read('juggler/SessionRoute.js'), /newProxyInfoWithAuth\(\s+proxy\.type,\s+proxy\.host,/);
  const protocol = read('juggler/protocol/Protocol.js');
  const methods = [...protocol.matchAll(/'(setBrowserProxy|setContextProxy)': \{\s+params: \{[^]*?\btype: t\.Enum\(\[([^\]]*)\]\)/g)];
  assert.deepEqual(methods.map(m => m[1]), ['setBrowserProxy', 'setContextProxy']);
  for (const [, method, types] of methods) assert.equal(types.replace(/\s/g, ''), "'http','https','socks','socks4'", method);
  for (const entry of fs.readdirSync(path.join(TREE, 'juggler'), { recursive: true }))
    if (/\.(js|mjs|sys\.mjs)$/.test(entry) && !entry.startsWith('tests')) assert.doesNotMatch(read(`juggler/${entry}`), /masque/i, entry);
  // The day any of this changes (a masque proxy for a session) this test is red: the CONNECT of the HTTP/3 tunnel
  // (Http3StreamTunnel::TryActivating) must then name the resolved address as the other two do, with a hook of its own.
  assert.doesNotMatch(read(`${HTTP}Http3StreamTunnel.cpp`), /Stealth/);
});