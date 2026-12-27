// When the exit of a context has no IPv6, a literal IPv6 destination fails the
// way connect() fails on a Windows machine that has the IPv6 stack and no IPv6
// route. That the exit has none is the fact of the context (StealthContextHasIPv6,
// StealthExitFamily.cpp), read here, where the retail Firefox receives the answer
// of the OS: no pref is written for it.
//
// The DNS family only keeps hostnames from resolving to AAAA; a literal such as
// http://[2001:db8::1]/ never goes through that: nsHostResolver::FromIPLiteral
// hands the address straight to the socket, so the page could load over a host
// IPv6 route the exit does not have. The one point every TCP connection of a
// page passes is nsSocketTransport::InitiateSocket (ordinary connections, Happy
// Eyeballs, WebSocket, fetch, XHR, DoH), which calls our wrapper in place of
// PR_Connect. The road to the user's own proxy is not a destination and is not
// judged: the address of an HTTP or HTTPS proxy goes to PR_Connect as it is,
// and the SOCKS layer connects to its proxy as Mozilla wrote it.
//
// An IPv4-mapped literal (::ffff:a.b.c.d, ::ffff:0:0/96 only) is a second rule
// of the same wrapper and does not depend on the declaration: a Firefox-style
// socket (IPV6_V6ONLY on) connecting to it fails on Windows with WSAEADDRNOTAVAIL,
// while Linux's dual-stack socket would connect over IPv4. Every OS now fails the
// Windows way (PR_ADDRESS_NOT_AVAILABLE_ERROR, nothing sent). Only a direct
// connection is judged by that rule. A destination behind a SOCKS proxy is judged by the
// route rule like a direct one (the exit is the proxy's), and its error is set
// the way the SOCKS layer of Mozilla reports a destination its proxy rejects
// (PR_UNKNOWN_ERROR, the real error in the OS error), which InitiateSocket reads
// as NS_ERROR_CONNECTION_REFUSED, with no proxy failover.
//
// The error is the real one: connect() gives WSAENETUNREACH, NSPR maps it to
// PR_NETWORK_UNREACHABLE_ERROR (win32_errors.c), ErrorAccordingToNSPR to
// NS_ERROR_CONNECTION_REFUSED: about:neterror "connectionFailure", a TypeError in
// fetch, an error event in XHR and WebSocket. No delay and no new error.
//
// Source guards (the predicate and its table run in the candidate's gtest
// filter, suite StealthDeclaredNetwork).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const HOOK = 'STEALTH-HOOK(network/ipv6-literal)';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

test('the errors are the Windows ones: WSAENETUNREACH and WSAEADDRNOTAVAIL, both NS_ERROR_CONNECTION_REFUSED', () => {
  const win = read('nsprpub/pr/src/md/windows/win32_errors.c');
  assert.match(win, /case WSAENETUNREACH:\s+case ERROR_NETWORK_UNREACHABLE:\s+prError = PR_NETWORK_UNREACHABLE_ERROR;/);
  assert.match(win, /case WSAEADDRNOTAVAIL:\s+case ERROR_INVALID_NETNAME:\s+prError = PR_ADDRESS_NOT_AVAILABLE_ERROR;/);
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  const map = body(sock, 'nsresult ErrorAccordingToNSPR(PRErrorCode errorCode) {');
  assert.match(map, /case PR_NETWORK_UNREACHABLE_ERROR:[\s\S]*case PR_ADDRESS_NOT_AVAILABLE_ERROR:[\s\S]*rv = NS_ERROR_CONNECTION_REFUSED;/);
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  assert.match(impl, /PR_NETWORK_UNREACHABLE_ERROR/);
  assert.match(impl, /PR_ADDRESS_NOT_AVAILABLE_ERROR/);
  // The IPv4-mapped literal is WSAEADDRNOTAVAIL too, on every OS.
  const mapped = body(impl, 'PRErrorCode StealthConnectError(');
  assert.match(mapped, /IPv6ADDR_IS_V4MAPPED\(&ip\)\) \{\s+return PR_ADDRESS_NOT_AVAILABLE_ERROR;/);
});

test('the predicate is pure, gated on the declaration, and exempts what retail connects', () => {
  const header = read('netwerk/base/StealthIPv6Literal.h');
  assert.match(header, /PRErrorCode StealthIPv6ConnectError\(const NetAddr& aAddr, bool aIPv6Disabled\);/);
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  const fn = body(impl, 'PRErrorCode StealthIPv6ConnectError(const NetAddr& aAddr, bool aIPv6Disabled) {');
  // Nothing without the declaration, nothing for IPv4 or a local socket.
  assert.match(fn, /if \(!aIPv6Disabled \|\| aAddr\.raw\.family != AF_INET6\) \{\s+return 0;/);
  // ::1 and link-local stay as they are.
  assert.match(fn, /IPv6ADDR_IS_LOOPBACK\(&ip\)/);
  assert.match(fn, /0xfe/);
  assert.match(fn, /0x80/);
  // An IPv4-mapped address is not a route question: StealthConnectError judges it.
  assert.match(fn, /if \(IPv6ADDR_IS_V4MAPPED\(&ip\)\) \{\s+return 0;/);
  // The classes the host answers the same way on every route table.
  assert.match(fn, /IPv6ADDR_IS_UNSPECIFIED\(&ip\)/);
  assert.match(fn, /ip\.u8\[0\] == 0xff/);
  // The predicate does not read prefs or the host.
  assert.doesNotMatch(fn, /StaticPrefs|Preferences::|getenv|PR_Connect|PR_SetError|PR_GetError/);
});

test('the IPv4-mapped rule is pure, independent of the declaration, direct-only, and ::ffff:0:0/96 only', () => {
  const header = read('netwerk/base/StealthIPv6Literal.h');
  assert.match(header, /enum class StealthConnectTarget \{\s+kDirect,\s+kBehindSocksProxy,?\s+\};/);
  assert.match(header, /PRErrorCode StealthConnectError\(const NetAddr& aAddr,\s+StealthConnectTarget aTarget,\s+bool aIPv6Disabled\);/);
  assert.doesNotMatch(header, /is IPv4's and is left alone/);
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  assert.doesNotMatch(impl, /IPv4's, not ours/);
  const fn = body(impl, 'PRErrorCode StealthConnectError(');
  assert.doesNotMatch(fn, /StaticPrefs|Preferences::|getenv|PR_Connect|PR_SetError|PR_GetError/);
  // Only the direct connection to a page-chosen literal: the gate comes first. A destination behind a proxy is judged by
  // the route rule like a direct one: the function names no exemption for it.
  const direct = fn.indexOf('aTarget == StealthConnectTarget::kDirect');
  const mappedAt = fn.indexOf('IPv6ADDR_IS_V4MAPPED(&ip)');
  assert.ok(direct >= 0 && mappedAt >= 0);
  assert.doesNotMatch(fn, /kBehindSocksProxy|return 0;/, 'a destination behind a proxy is not exempt');
  assert.ok(direct < mappedAt, 'only a direct connection is judged as a mapped literal');
  // The mapped rule does not look at the declaration: it sits before the pref-gated route rule.
  assert.ok(mappedAt < fn.indexOf('StealthIPv6ConnectError('), 'mapped is judged before the route rule');
  // The macro is ::ffff:0:0/96: the first 80 bits zero, then ffff. Not ::ffff:0:a.b.c.d, not ::a.b.c.d.
  const dns = read('netwerk/dns/DNS.h');
  assert.match(dns, /#define IPv6ADDR_IS_V4MAPPED\(a\)\s+\\\s+\(\(\(a\)->u32\[0\] == 0\) && \(\(a\)->u32\[1\] == 0\) && \(\(a\)->u8\[8\] == 0\) && \\\s+\(\(a\)->u8\[9\] == 0\) && \(\(a\)->u8\[10\] == 0xff\) && \(\(a\)->u8\[11\] == 0xff\)\)/);
  // The family check keeps IPv4 destinations out: they are AF_INET, never mapped.
  assert.match(fn, /aAddr\.raw\.family == AF_INET6/);
});

test('a page literal reaches the hook as a mapped AF_INET6 address: the URL, the resolver and NSPR keep it', () => {
  // The URL host is serialized as hex groups (::ffff:102:304), never folded to dotted IPv4.
  const mozurl = read('netwerk/base/mozurl/src/lib.rs');
  assert.match(mozurl, /pub extern "C" fn rusturl_parse_ipv6addr[\s\S]*url::Host::parse\(ip6\)[\s\S]*write!\(addr, "\{host\}"\)/);
  const host = read('third_party/rust/url/src/host.rs');
  const w = body(host, 'fn write_ipv6(addr: &Ipv6Addr, f: &mut Formatter<\'_>) -> fmt::Result {');
  assert.match(w, /write!\(f, "\{:x\}", segments\[i as usize\]\)/);
  assert.doesNotMatch(w, /to_ipv4|octets\(\)/);
  // The resolver parses the host with NetAddr::InitFromString and hands the result over as it is.
  const resolver = read('netwerk/dns/nsHostResolver.cpp');
  assert.match(resolver, /NS_SUCCEEDED\(tempAddr\.InitFromString\(host\)\)[\s\S]{0,300}result = FromIPLiteral\(addrRec, tempAddr\);/);
  assert.match(resolver, /aAddrRec->addr = MakeUnique<NetAddr>\(aAddr\);/);
  const dns = read('netwerk/dns/DNS.cpp');
  assert.match(dns, /PR_StringToNetAddr\(PromiseFlatCString\(aString\)\.get\(\), &prAddr\)/);
  // NSPR's parser answers PR_AF_INET6 for a mapped literal.
  const nspr = read('nsprpub/pr/src/misc/prnetdb.c');
  assert.match(nspr, /rv = StringToV6Addr\(string, &addr->ipv6\.ip\);\s+if \(1 == rv\) \{\s+addr->raw\.family = PR_AF_INET6;/);
  // The socket takes that address from the resolver record, the family intact.
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  assert.match(sock, /mDNSRecord->GetNextAddr\(SocketPort\(\), &mNetAddr\)/);
});

test('an IPv4 destination is AF_INET, never mapped: nothing in the resolver or the socket layer builds a mapped address', () => {
  // getaddrinfo is not asked for mapped answers (no PR_AI_V4MAPPED / AI_V4MAPPED).
  assert.doesNotMatch(read('netwerk/dns/GetAddrInfo.cpp'), /V4MAPPED/);
  // The only mapped address the network code builds is the SOCKS layer's own proxy address.
  const socks = read('netwerk/socket/nsSOCKSIOLayer.cpp');
  const fix = body(socks, 'void nsSOCKSSocketInfo::FixupAddressFamily(PRFileDesc* fd, NetAddr* proxy) {');
  assert.match(fix, /memset\(proxyp \+ 10, 0xff, 2\);/);
  assert.match(fix, /\(char\*\)&mInternalProxyAddr\.inet\.ip/);
  const connect = body(socks, 'PRStatus nsSOCKSSocketInfo::ConnectToProxy(PRFileDesc* fd) {');
  assert.ok(connect.indexOf('FixupAddressFamily(fd, &proxy)') < connect.indexOf('methods->connect(fd->lower, &prProxy, mTimeout)'));
  for (const rel of ['netwerk/dns/nsHostResolver.cpp', 'netwerk/dns/DNSUtils.cpp', 'netwerk/dns/nsDNSService2.cpp', 'netwerk/dns/TRR.cpp', 'netwerk/dns/DNSPacket.cpp'])
    assert.doesNotMatch(read(rel), /u8\[10\] = 0xff|memset\([^)]*0xff, 2\)|IPv6ADDR_IS_V4MAPPED|PR_IpAddrV4Mapped/, rel);
});

test('the connect wrapper takes the fact of the exit, fails without touching the network, and otherwise is PR_Connect', () => {
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  const fn = body(impl, 'PRStatus StealthConnect(PRFileDesc* aFd, const NetAddr& aAddr,');
  // The target (behind a proxy, direct) and the fact of the exit are the predicate's inputs.
  assert.match(fn, /StealthConnectError\(aAddr, aTarget, !aExitHasIPv6\)/);
  // A destination behind a SOCKS proxy gets the error as the SOCKS layer of Mozilla sets a rejection by its proxy
  // (PR_UNKNOWN_ERROR, the real error in the OS error); any other target gets it as the code of the call.
  assert.match(fn, /if \(aTarget == StealthConnectTarget::kBehindSocksProxy\) \{(?:\s*\/\/[^\n]*\n)*\s+PR_SetError\(PR_UNKNOWN_ERROR, error\);\s+\} else \{\s+PR_SetError\(error, 0\);\s+\}\s+return PR_FAILURE;/);
  const socks = read('netwerk/socket/nsSOCKSIOLayer.cpp');
  assert.match(body(socks, 'void nsSOCKSSocketInfo::HandshakeFinished(PRErrorCode err) {'), /PR_SetError\(PR_UNKNOWN_ERROR, err\);/);
  // The transport reads it from the OS error, on the very condition that makes the target kBehindSocksProxy.
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  assert.match(sock, /else if \(PR_UNKNOWN_ERROR == code && mProxyTransparent &&\s+!mProxyHost\.IsEmpty\(\)\) \{\s+code = PR_GetOSError\(\);\s+rv = ErrorAccordingToNSPR\(code\);/);
  assert.match(fn, /return PR_Connect\(aFd, aPrAddr, aTimeout\);/);
  // No pref: the DNS pref is not the fact, and nothing of ours reads it.
  assert.doesNotMatch(impl, /StaticPrefs|disableIPv6/);
});

test('nsSocketTransport::InitiateSocket connects only through the wrapper; a SOCKS destination is its own target', () => {
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  assert.match(sock, /#include "StealthIPv6Literal\.h"\s+\/\/ STEALTH-HOOK\(network\/ipv6-literal\)/);
  const init = body(sock, 'nsresult nsSocketTransport::InitiateSocket() {');
  // The only entry: the one connect of the function is the wrapper, and no other code of the file starts a connect.
  assert.equal(init.match(/= PR_Connect\(/g), null);
  const code = sock.split('\n').filter(l => !/^\s*\/\//.test(l)).join('\n');
  assert.equal(code.match(/\bPR_Connect\(/g), null);
  const lines = init.split('\n').filter(l => l.includes('StealthConnect('));
  assert.equal(lines.length, 1);
  assert.ok(lines[0].includes(HOOK), 'the hook is on the line');
  assert.equal(sock.match(/StealthConnect\(/g).length, 1);
  // The transport itself is handed over: PR_Connect's own arguments, and one of ours in front.
  assert.match(lines[0], /status = StealthConnect\(this, fd, &prAddr, NS_SOCKET_CONNECT_TIMEOUT\);/);
  // One line of ours in the class: the friend that reads the three fields (the destination the socket resolved, and
  // the transport's own proxy fields).
  const header = read('netwerk/base/nsSocketTransport2.h');
  assert.match(header, /  friend class nsSocketInputStream;\n  friend struct StealthSocketTransportAccess;  \/\/ STEALTH-HOOK\(network\/ipv6-literal\)\n  friend class nsSocketOutputStream;\n/);
  // The fact of the exit is the one of the user context of the transport's own attributes.
  assert.match(read('netwerk/base/StealthIPv6Literal.cpp'), /static PRStatus Connect\(nsSocketTransport\* aTransport, PRFileDesc\* aFd,\s+const PRNetAddr\* aPrAddr, PRIntervalTime aTimeout\) \{\s+(?:\/\/[^\n]*\n\s+)?return StealthConnect\(\s*aTransport->mNetAddr, aTransport->mProxyTransparent,\s+aTransport->mProxyHost,\s+StealthContextHasIPv6\(aTransport->mOriginAttributes\.mUserContextId\),\s+aFd, aPrAddr, aTimeout\);/);
  // The failure is read like a connect() failure, on the very next line.
  const at = init.indexOf('StealthConnect(');
  assert.match(init.slice(at, at + 400), /PRErrorCode code = PR_GetError\(\);/);
  // Behind a SOCKS proxy mNetAddr is the destination, which the proxy reaches: the IPv6 route rule applies to it, the
  // IPv4-mapped rule does not. The decision is made in our function, on those fields.
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  const fn = body(impl, 'PRStatus StealthConnect(const NetAddr& aAddr, bool aProxyTransparent,');
  // An HTTP or HTTPS proxy (a proxy host, not transparent) is the road to the user's proxy: the connect is PR_Connect.
  assert.match(fn, /if \(!aProxyTransparent && !aProxyHost\.IsEmpty\(\)\) \{\s+return PR_Connect\(aFd, aPrAddr, aTimeout\);\s+\}/);
  assert.match(fn, /aProxyHost\.IsEmpty\(\)\s*\?\s*StealthConnectTarget::kDirect\s*:\s*StealthConnectTarget::kBehindSocksProxy/);
  assert.match(fn, /return StealthConnect\(aFd, aAddr, target, aExitHasIPv6, aPrAddr, aTimeout\);/);
});

test('the road to a SOCKS proxy is Mozilla\'s own connect: the exit of a context says nothing about it', () => {
  const socks = read('netwerk/socket/nsSOCKSIOLayer.cpp');
  assert.doesNotMatch(socks, /StealthIPv6|StealthHopConnect|STEALTH-HOOK\(network\/ipv6-literal\)/);
  const fn = body(socks, 'PRStatus nsSOCKSSocketInfo::ConnectToProxy(PRFileDesc* fd) {');
  assert.match(fn, /status = fd->lower->methods->connect\(fd->lower, &prProxy, mTimeout\);\n/);
  assert.doesNotMatch(read('netwerk/base/StealthIPv6Literal.cpp'), /kSocksProxyHop|StealthLaunchExitHasIPv6/);
});

test('no other code decides: neither the HTTP channel, nor the DNS service, nor the resolver is hooked', () => {
  for (const rel of ['netwerk/protocol/http/nsHttpChannel.cpp', 'netwerk/dns/nsHostResolver.cpp',
    'netwerk/dns/nsDNSService2.cpp', 'netwerk/protocol/websocket/WebSocketChannel.cpp'])
    assert.doesNotMatch(read(rel), /StealthIPv6/, rel);
});

test('the build lists the source, and the gtest runs in a suite the candidate filter selects', (t) => {
  assert.match(read('netwerk/base/moz.build'), /UNIFIED_SOURCES \+= \["StealthExitFamily\.cpp", "StealthIPv6Literal\.cpp"\]\s+# STEALTH-HOOK\(network\/ipv6-literal\)/);
  assert.match(read('netwerk/test/gtest/moz.build'), /include\("stealth\.build"\)  # STEALTH-HOOK\(network\/proxy-udp\)/);
  assert.match(read('netwerk/test/gtest/stealth.build'), /SOURCES \+= \[[^\]]*"TestStealthIPv6Literal\.cpp",/);
  const test = read('netwerk/test/gtest/TestStealthIPv6Literal.cpp');
  assert.match(test, /TEST\(StealthDeclaredNetwork, AnIPv6LiteralFailsLikeAHostWithNoIPv6Route\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, NothingIsBlockedWhileIPv6IsDeclared\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, TheConnectFailsWithTheRealErrorAndSendsNothing\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, AnIPv4MappedLiteralFailsLikeWindowsWhateverTheDeclaration\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, AnIPv4MappedAddressIsLeftAloneBehindASocksProxy\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, TheSameConnectIsNotRefusedWhileTheExitHasIPv6\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, AnHttp3PeerOnIPv6IsRefusedWhenTheExitHasNoIPv6\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, AnIPv6DestinationBehindASocksProxyIsUnreachableWhenTheExitHasNoIPv6\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, ARefusedDestinationBehindASocksProxyFailsAsWhenTheProxyRefusesIt\)/);
  assert.match(test, /TEST\(StealthDeclaredNetwork, TheAddressOfAnHttpProxyIsNotJudged\)/);
  assert.match(read('netwerk/test/gtest/stealth.build'), /SOURCES \+= \[[^\]]*"TestStealthExitFamily\.cpp",/);
  const family = read('netwerk/test/gtest/TestStealthExitFamily.cpp');
  assert.match(family, /TEST\(StealthDeclaredNetwork, TheExitOfAContextIsTheProxysOrTheLaunchs\)/);
  // The UDP test of the connection behind a SOCKS5 proxy sets the roads of the contexts, so it lives with the tests that do.
  assert.match(family, /TEST\(StealthDeclaredNetwork, AnHttp3PeerBehindASocksProxyIsUnreachableWhenTheExitHasNoIPv6\)/);
  assert.match(family, /TEST\(StealthDeclaredNetwork, TheFactOfTheLaunchIsTheDeclarationsAndRetailWithout\)/);
  assert.match(family, /TEST\(StealthDeclaredNetwork, TheContextIsReadFromTheRoadsPref\)/);
  assert.doesNotMatch(test, /disableIPv6|Preferences::/);
  for (const row of ['2001:db8::1', '::1', 'fe80::1', 'ff02::1', '::ffff:192.0.2.4', '::ffff:127.0.0.1', '::ffff:0:192.0.2.4', '::192.0.2.4', '"::"', '192.0.2.4'])
    assert.ok(test.includes(row), row);
  // The candidate runs every suite of tools/gtest-suites.json, which the series' `check` holds to every suite the source defines.
});

test('the UDP socket of HTTP/3 is refused before its bind, as the first statement of InitCommon, by the exit of its context', () => {
  const udp = read('netwerk/protocol/http/HttpConnectionUDP.cpp');
  assert.match(udp, /\n#include "StealthHttp3Socks\.h"  \/\/ STEALTH-HOOK\(network\/proxy-udp\)\n#include "StealthIPv6Literal\.h"  \/\/ STEALTH-HOOK\(network\/ipv6-literal\)\n/);
  const init = body(udp, 'nsresult HttpConnectionUDP::InitCommon(nsIUDPSocket* aSocket,');
  // The guard is the first statement, with the marker, and the only line of the folder in the function.
  assert.match(init, /bool isInTunnel\) \{\n  if \(StealthUdpPeerRefused\(this, aPeerAddr, isInTunnel\)\) return StealthUdpRefusal\(mConnInfo, NS_ERROR_CONNECTION_REFUSED, mErrorBeforeConnect, mSocket\);  \/\/ STEALTH-HOOK\(network\/ipv6-literal\)\n  mSocket = aSocket;\n/);
  assert.equal((udp.match(/StealthUdpPeerRefused\(/g) || []).length, 1);
  // Before every bind of the function.
  assert.ok(init.indexOf('StealthUdpPeerRefused(') < init.indexOf('InitWithAddress('));
  // NS_ERROR_CONNECTION_REFUSED is what the TCP connect refusal becomes: PR_NETWORK_UNREACHABLE_ERROR -> ErrorAccordingToNSPR.
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  const map = body(sock, 'nsresult ErrorAccordingToNSPR(PRErrorCode errorCode) {');
  assert.match(map, /case PR_NETWORK_UNREACHABLE_ERROR:[\s\S]*rv = NS_ERROR_CONNECTION_REFUSED;/);
  // The function: not in a tunnel, with a SOCKS5 proxy or none (the peer is judged like a direct one), the user context of
  // the connection's own attributes.
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  const fn = body(impl, 'bool StealthUdpPeerRefused(HttpConnectionBase* aConn, const NetAddr& aPeer,');
  assert.match(fn, /aConn->ConnectionInfo\(\)/);
  assert.match(fn, /if \(aIsInTunnel \|\| info->IsHttp3ProxyConnection\(\) \|\|\s+aPeer\.raw\.family != AF_INET6\) \{\s+return false;/);
  assert.doesNotMatch(fn, /UsingProxy/);
  // The peer of a connection to an HTTP/3 proxy (MASQUE) is the proxy, not the destination: the one exemption left.
  assert.match(read('netwerk/protocol/http/HttpConnectionUDP.cpp'), /mConnInfo->IsHttp3ProxyConnection\(\)\s+\? mConnInfo->ProxyPort\(\)/);
  assert.match(fn, /StealthContextHasIPv6\(info->GetOriginAttributes\(\)\.mUserContextId\)/);
  // The predicate's class is the TCP one's: StealthIPv6ConnectError says "no route", and only that is refused.
  const pure = body(impl, 'bool StealthUdpPeerIsUnreachable(const NetAddr& aPeer, bool aExitHasIPv6) {');
  assert.doesNotMatch(pure, /aDirect/);
  assert.match(pure, /StealthIPv6ConnectError\(aPeer, true\) == PR_NETWORK_UNREACHABLE_ERROR/);
  assert.doesNotMatch(pure, /StaticPrefs|Preferences::|getenv/);
});

test('the fact of the exit is read by one file, from the roads of the registry and the launch, never from the DNS pref', () => {
  const header = read('netwerk/base/StealthExitFamily.h');
  assert.match(header, /bool StealthLaunchExitHasIPv6\(\);/);
  assert.match(header, /bool StealthContextHasIPv6\(uint32_t aUserContextId\);/);
  const impl = read('netwerk/base/StealthExitFamily.cpp');
  assert.doesNotMatch(impl, /disableIPv6|Preferences::/);
  // The launch: the one parser of the declared network, under MOZ_WEBRTC only, true without a declaration.
  const launch = body(impl, 'bool StealthLaunchHasIPv6From(const char* aDeclaration) {');
  assert.match(launch, /#ifdef MOZ_WEBRTC[\s\S]*nr_stealth_declared_has_ipv6\(aDeclaration, &has\)[\s\S]*return true;[\s\S]*return has != 0;[\s\S]*#else[\s\S]*return true;[\s\S]*#endif/);
  assert.match(impl, /getenv\("STEALTHFOX_WEBRTC_NETWORK"\)/);
  assert.match(impl, /#ifdef MOZ_WEBRTC\n#  include "transport\/nr_stealth_network\.h"\n#endif/);
  // A context with an entry of its own with a proxy type in the roads (the "*" entry is not its own) takes the families of that entry, any other the launch.
  const fact = body(impl, 'bool StealthExitHasIPv6ForTests(uint32_t aUserContextId,');
  // The "*" entry and an entry with no kind of proxy are not a context's own road: one helper answers only for an own entry with a kind.
  const own = body(impl, 'Maybe<StealthRoad> StealthOwnProxyRoad(const Maybe<StealthRoad>& aRoad,');
  assert.match(own, /if \(aRoad && aOwnEntry && aRoad->mProxy != StealthRouteProxy::kNone\) \{\s+return aRoad;\s+\}\s+return Nothing\(\);/);
  // The own road is read in one place and in two statements: the road (from a value of the roads, or from the declared pref), then the flag
  // of the own entry that this read wrote. The order of the arguments of one call is unspecified (clang-cl evaluates them from the right),
  // so the flag is never read as an argument beside the call that writes it.
  const ownOf = body(impl, 'Maybe<StealthRoad> StealthOwnProxyRoadOf(');
  assert.match(ownOf, /bool own = false;\s+const Maybe<StealthRoad> found =\s+aRoads \? StealthRoadFrom\(\*aRoads, aUserContextId, &own, nullptr,\s+aBrowserWide\)\s+: StealthRoadOf\(aUserContextId, &own, nullptr, aBrowserWide\);\s+return StealthOwnProxyRoad\(found, own\);/);
  assert.equal((impl.match(/StealthRoad(From|Of)\(/g) || []).length, 2);
  assert.doesNotMatch(impl, /StealthOwnProxyRoad\(\s*StealthRoad(From|Of)\(/);
  // The facts of the families call it: the value of the roads and the launch's answer, or the declared roads and the launch's own fact.
  assert.match(body(impl, 'bool StealthFamilyOfContext(const Maybe<StealthRoad>& aRoad,'), /return aRoad \? \(\*aRoad\)\.\*aFamily : aLaunchHas;/);
  assert.match(fact, /StealthFamilyOfContext\(StealthOwnProxyRoadOf\(aUserContextId, &aRoads\),\s+&StealthRoad::mV6, aLaunchHasIPv6\);/);
  assert.match(body(impl, 'bool StealthContextHasIPv6(uint32_t aUserContextId) {'), /StealthFamilyOfContext\(StealthOwnProxyRoadOf\(aUserContextId, nullptr\),\s+&StealthRoad::mV6, StealthLaunchExitHasIPv6\(\)\);/);
  assert.match(body(impl, 'bool StealthExitHasIPv4ForTests(uint32_t aUserContextId,'), /StealthFamilyOfContext\(StealthOwnProxyRoadOf\(aUserContextId, &aRoads\),\s+&StealthRoad::mV4, aLaunchHasIPv4\);/);
  assert.match(body(impl, 'bool StealthContextHasIPv4(uint32_t aUserContextId) {'), /StealthFamilyOfContext\(StealthOwnProxyRoadOf\(aUserContextId, nullptr\),\s+&StealthRoad::mV4, StealthLaunchExitHasIPv4\(\)\);/);
  // The pref: the one registry of the roads, in the file of ours, with the prefix the socket process follows.
  const yaml = read('modules/libpref/init/StealthPrefList.yaml');
  assert.match(yaml, /- name: network\.trr\.stealth\.roads\n  type: DataMutexString\n  value: ""\n  mirror: always\n/);
  assert.match(read('netwerk/base/nsIOService.cpp'), /static const char\* gCallbackPrefsForSocketProcess\[\] = \{[\s\S]*?"network\.trr\.",/);
});

test('the order of the answer of a lookup of the session is made where the answer enters the resolver, before preferIPv6: the IPv4 addresses first on an exit with no IPv6, and every consumer reads it from there', () => {
  // The UDP peer of HTTP/3 is Mozilla's: the hook of Init is gone, and the failure check of GetNextAddr follows its line.
  const udp = read('netwerk/protocol/http/HttpConnectionUDP.cpp');
  assert.doesNotMatch(udp, /StealthUdpPeerOfTheExit/);
  assert.match(udp, /  nsresult rv = dnsAddrRecord->GetNextAddr\(port, &peerAddr\);\n  if \(NS_FAILED\(rv\)\) \{\n/);
  assert.doesNotMatch(read('netwerk/base/StealthIPv6Literal.cpp'), /StealthUdpPeerOfTheExit/);
  assert.doesNotMatch(read('netwerk/base/StealthIPv6Literal.h'), /StealthUdpPeerOfTheExit/);
  // One hook line in CompleteLookupLocked, right after `RefPtr<AddrInfo> newRRSet(aNewRRSet);`, where the answer of a lookup enters the resolver,
  // with the exact text, and the only call in the file. It comes before Mozilla compares the answer with the record (different_rrset) and
  // before the block of network.dns.preferIPv6, so Mozilla stores the answer, increments the generation and orders it by its own pref.
  const resolver = read('netwerk/dns/nsHostResolver.cpp');
  assert.match(resolver, /  RefPtr<AddrInfo> newRRSet\(aNewRRSet\);\n  newRRSet = StealthSessionOrderOfTheExit\(rec->mEffectiveTRRMode, rec->mTrrServer, rec->originSuffix, newRRSet\);  \/\/ STEALTH-HOOK\(network\/doh\)\n  MOZ_ASSERT\(NS_FAILED\(status\) \|\| newRRSet->Addresses\(\)\.Length\(\) > 0\);/);
  assert.equal((resolver.match(/StealthSessionOrderOfTheExit\(/g) || []).length, 1);
  const hookAt = resolver.indexOf('StealthSessionOrderOfTheExit(');
  assert.ok(hookAt < resolver.indexOf('different_rrset(rawPtr->addr_info, newRRSet)', hookAt - 1));
  assert.ok(hookAt < resolver.indexOf('StaticPrefs::network_dns_preferIPv6()', hookAt));
  assert.doesNotMatch(resolver, /StealthSessionOrderOfTheExit\([^)]*addr_info_gencnt/);
  // The function: the context of the session's lookup, the fact of the exit, the one rule, and the record rebuilt as preferIPv6 does.
  const dns = read('netwerk/dns/StealthSessionResolver.cpp');
  const hook = body(dns, 'already_AddRefed<AddrInfo> StealthSessionOrderOfTheExit(');
  assert.match(hook, /StealthSessionContextOfLookup\(/);
  assert.match(hook, /StealthContextHasIPv6\(/);
  assert.match(hook, /StealthContextHasIPv4\(/);
  assert.match(hook, /StealthExitFamilyFirst\(/);
  assert.match(hook, /aInfo->Build\(\)/);
  assert.match(hook, /builder\.SetAddresses\(/);
  assert.doesNotMatch(hook, /GenCnt/);
  // The session's lookup is read once: the retry of the TRR query, its end after a 407 and the order of the record take the same function.
  assert.equal((dns.match(/StealthSessionContextOfLookup\(/g) || []).length, 4);
  assert.match(body(dns, 'bool StealthSessionRetryTRR(nsIRequest::TRRMode aMode,'), /StealthSessionContextOfLookup\(aMode, aTrrServer, aOriginSuffix\)/);
  assert.match(body(dns, 'Maybe<bool> StealthSessionRetriesAfterProxyAuth('), /StealthSessionContextOfLookup\(aMode, aTrrServer, aOriginSuffix\)/);
  assert.match(body(dns, 'Maybe<uint32_t> StealthSessionContextOfLookup(nsIRequest::TRRMode aMode,'), /StealthContextHasProxy\(contextId, StealthDeclaredRoads\(\)\)/);
  // The family rule is written once, in the file of the fact; the CONNECT and the order of the record both call it.
  const family = read('netwerk/base/StealthExitFamily.cpp');
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  assert.equal((family.match(/raw\.family == AF_INET\b/g) || []).length, 1);
  assert.doesNotMatch(read('netwerk/protocol/http/StealthConnectTarget.cpp'), /raw\.family == AF_INET\b/);
  assert.doesNotMatch(impl, /raw\.family == AF_INET\b/);
  assert.match(read('netwerk/protocol/http/StealthConnectTarget.cpp'), /StealthNextAddrOfTheExit\(record\.get\(\), 0, aExitHasIPv4, aExitHasIPv6, &addr\)/);
  assert.match(body(family, 'nsresult StealthNextAddrOfTheExit('), /StealthExitHasFamilyOf\(addr, aExitHasIPv4, aExitHasIPv6\)/);
  assert.match(body(family, 'bool StealthExitFamilyFirst('), /StealthExitHasFamilyOf\(addr, aExitHasIPv4, aExitHasIPv6\)/);
  // The header of the rule does not include DNS.h (it comes after the nICEr headers in StealthExitReflex.cpp).
  assert.doesNotMatch(read('netwerk/base/StealthExitFamily.h'), /#include "mozilla\/net\/DNS\.h"/);
  // The gtest runs them in the suite the candidate selects.
  const family_test = read('netwerk/test/gtest/TestStealthExitFamily.cpp');
  for (const name of ['TheAddressAConnectionTakesIsTheFirstOfTheRecordOfAFamilyTheExitHas',
    'TheExitFamilyFirstIsAStablePartition',
    'ALookupOfTheSessionOnAnExitWithoutIPv6FinishesWithTheIPv4AddressesFirst',
    'OnAnExitWithIPv6TheOrderOfTheRecordStays',
    'ALookupThatIsNotTheSessionsKeepsItsOrder',
    'ARecordOfOnlyIPv6AddressesKeepsItsOrderAndTheUdpSocketRefusesItsFirstAddress'])
    assert.match(family_test, new RegExp(`TEST\\(StealthDeclaredNetwork, ${name}\\)`), name);
  assert.doesNotMatch(family_test, /StealthUdpPeerOfTheExit|AnHttp3PeerIsTheFirstAddress|ADirectHttp3PeerIsTheFirstAddress/);
});

test('nsIOService has no hook of the declared network any more: nothing writes the DNS pref', () => {
  const text = read('netwerk/base/nsIOService.cpp');
  assert.doesNotMatch(text, /StealthApplyDeclared|StealthIPv6Literal|STEALTH-HOOK\(fingerprint\/webrtc\/declared-network\)/);
  assert.match(text, /nsresult nsIOService::Init\(\) \{\n  SSLTokensCache::Init\(\);\n/);
});
