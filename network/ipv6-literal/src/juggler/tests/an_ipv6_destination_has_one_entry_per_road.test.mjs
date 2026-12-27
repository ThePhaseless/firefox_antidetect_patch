// An IPv6 destination reaches the network by two roads that read the fact of the exit (StealthContextHasIPv6,
// StealthExitFamily.cpp), each at ONE entry, as the retail Firefox receives the answer from the OS. Behind a SOCKS
// proxy the destination fails locally, as on a host with no IPv6 route, the same as a direct one:
//
//   TCP  every PR_Connect of a transport is StealthConnect (nsSocketTransport2.cpp); the address of a proxy is not a destination and is not judged;
//   UDP  the one UDP socket a page's HTTP/3 opens is HttpConnectionUDP's, and its guard is the first statement
//        of InitCommon (before any bind);
//
// A lookup reads no fact of the exit: it asks for the family its caller gave (A and AAAA, as in retail).
//
// A second road is the fault this test keeps out: a socket opened elsewhere would go to an IPv6 address the exit
// does not have, while the rest of the browser says it has none. So every site of netwerk/, dom/ and
// security/manager/ssl/ (tests aside) that opens a socket or creates a transport is listed here, with the reason
// a page reaches it or not; a new site, or one that goes, fails the test until it is judged.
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
const HOOK = 'STEALTH-HOOK(network/ipv6-literal)';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

// The text from a marker to the next one.
function between(text, startMarker, endMarker) {
  const start = text.indexOf(startMarker);
  assert.ok(start >= 0, startMarker);
  const end = text.indexOf(endMarker, start + startMarker.length);
  assert.ok(end > start, endMarker);
  return text.slice(start, end);
}

// The code lines of a file: a line that is only a comment is not a site.
const codeLines = text => text.split('\n').filter(line => {
  const t = line.trim();
  return !(t.startsWith('//') || t.startsWith('*') || t.startsWith('/*'));
});

const SOURCES = execFileSync('git', ['ls-files', 'netwerk', 'dom', 'security/manager/ssl'], { cwd: TREE, encoding: 'utf8', maxBuffer: 1 << 26 })
  .split('\n')
  .filter(f => /\.(cpp|cc|mm|h)$/.test(f) && !/(^|\/)(test|tests|gtest|fuzztest|crashtests)\//.test(f));

// Counts of the matches of `pattern` in each source, comment lines aside.
function sitesOf(pattern) {
  const found = {};
  for (const rel of SOURCES) {
    let n = 0;
    for (const line of codeLines(read(rel))) n += (line.match(pattern) || []).length;
    if (n) found[rel] = n;
  }
  return found;
}

// A socket is opened, or a transport is made, here.
const OPENS = /\bPR_OpenTCPSocket\b|\bPR_OpenUDPSocket\b|\bPR_NewTCPSocket\w*|\bPR_NewUDPSocket\w*|@mozilla\.org\/network\/udp-socket;1|\bNS_UDPSOCKET_CONTRACTID\b|\bCreateTransport\b|\bCreateRoutedTransport\b/g;

// file: [number of sites, does a page reach it, why]. `road` names the entry that decides when a page does.
const OPEN_SITES = {
  'netwerk/base/nsSocketTransport2.cpp': [1, 'tcp', 'the one TCP socket of every transport (pages, fetch, XHR, WebSocket, DoH, Happy Eyeballs, a proxy hop of HTTP); its connect is StealthConnect'],
  'netwerk/base/nsSocketTransportService2.cpp': [3, 'tcp', 'CreateTransport and CreateRoutedTransport only make the transport object; the socket opens in nsSocketTransport::InitiateSocket'],
  'netwerk/protocol/http/ConnectionEstablisher.cpp': [2, 'tcp', 'a page\'s HTTP connection: a transport, its connect is StealthConnect'],
  'netwerk/protocol/http/DnsAndConnectSocket.cpp': [2, 'tcp', 'a page\'s HTTP connection (and Happy Eyeballs): a transport, its connect is StealthConnect'],
  'dom/media/webrtc/transport/ipc/WebrtcTCPSocket.cpp': [1, 'tcp', 'the TCP socket of a PeerConnection (TURN/ICE-TCP): a transport, its connect is StealthConnect'],
  'netwerk/protocol/http/HttpConnectionUDP.cpp': [1, 'udp', 'the UDP socket of a page\'s HTTP/3 connection: the guard is the first statement of InitCommon'],
  'netwerk/base/nsUDPSocket.cpp': [1, 'udp', 'the implementation of nsIUDPSocket; it is reached by the creators below only (HttpConnectionUDP: guarded; the chrome UDPSocket; the proxied UDP layers)'],
  'netwerk/socket/nsUDPSocketProvider.cpp': [1, 'none', 'the plain UDP socket provider of a socket transport with the "udp" type; a page cannot ask for one (no transport type reaches it from a page)'],
  'netwerk/socket/nsSOCKSIOLayer.cpp': [2, 'none', 'a probe socket (the family of the proxy, the system\'s IPv6 support) that is closed at once; the hop to the proxy is the layer\'s own connect, the road to the user\'s proxy, not judged'],
  'netwerk/socket/nsSOCKSSocketProvider.cpp': [3, 'tcp', 'the socket of a SOCKS transport: the socket the transport connects with StealthConnect (the destination behind the proxy is judged by the route rule, and fails locally when the exit has no IPv6)'],
  'netwerk/socket/nsSOCKSUDPIOLayer.cpp': [1, 'none', 'the TCP control connection of a SOCKS5 UDP association to the proxy the context is given, never a destination a page chooses'],
  'security/manager/ssl/nsNSSIOLayer.cpp': [1, 'tcp', 'the TLS socket of a transport (type "ssl"): the transport connects it with StealthConnect'],
  'netwerk/base/nsServerSocket.cpp': [1, 'none', 'a listening socket (a server on this machine): no destination'],
  'netwerk/base/PollableEvent.cpp': [3, 'none', 'the wake-up pipe of the socket thread, over the loopback of this machine'],
  'netwerk/base/Tickler.cpp': [1, 'none', 'Android radio wake-up: a UDP socket with a TTL of 1 that is never given a page\'s address'],
  'netwerk/base/ProxyAutoConfig.cpp': [1, 'none', 'myIpAddress() of a PAC script: the script is the proxy configuration\'s, run by the host, and a connected UDP socket sends nothing'],
  'netwerk/base/Dashboard.cpp': [2, 'none', 'the connection test of about:networking, a chrome page; its transport is StealthConnect all the same'],
  'netwerk/build/nsNetCID.h': [2, 'none', 'the contract id of nsIUDPSocket: a definition, no site'],
  'dom/network/UDPSocket.cpp': [1, 'none', 'the UDPSocket interface is [ChromeOnly] (UDPSocket.webidl), with a pref that is off'],
  'dom/network/UDPSocketParent.cpp': [1, 'none', 'the parent of the chrome UDPSocket'],
  'dom/network/TCPSocket.cpp': [1, 'none', 'TCPSocket exists for the system principal only (ShouldTCPSocketExist); a transport all the same'],
  'dom/media/webrtc/transport/nr_socket_prsock.cpp': [2, 'declared', 'WebRTC candidates: the interfaces and their family are the declared network\'s (nr_stealth_network), never the host\'s'],
};

test('every site that opens a socket or creates a transport is judged: a new one fails here', () => {
  const found = sitesOf(OPENS);
  const listed = Object.fromEntries(Object.entries(OPEN_SITES).map(([file, [n]]) => [file, n]));
  assert.deepEqual(found, listed);
  for (const [file, [, road, why]] of Object.entries(OPEN_SITES)) {
    assert.ok(['tcp', 'udp', 'none', 'declared'].includes(road), file);
    assert.ok(why.length > 20, file + ': a reason is written');
  }
});

// A connect starts here.
const CONNECTS = /\bPR_Connect\(/g;
const CONNECT_SITES = {
  'netwerk/base/StealthIPv6Literal.cpp': [2, 'the wrapper itself: the one PR_Connect of a transport, judged for a destination and plain for the road to an HTTP or HTTPS proxy'],
  'netwerk/base/nsUDPSocket.cpp': [1, 'nsUDPSocket::Connect of a UDP socket: only the creators of nsUDPSocket reach it (the chrome UDPSocket, the proxied UDP layers); a connected UDP socket of HTTP/3 is never given a peer by it'],
  'netwerk/socket/nsSOCKSUDPIOLayer.cpp': [1, 'the connection of a SOCKS5 UDP association to its proxy'],
  'netwerk/base/PollableEvent.cpp': [1, 'the wake-up pipe, the loopback of this machine'],
  'netwerk/base/ProxyAutoConfig.cpp': [1, 'myIpAddress() of a PAC script, a connected UDP socket that sends nothing'],
  'dom/media/webrtc/transport/nr_socket_prsock.cpp': [1, 'WebRTC: the candidate\'s address of the declared network'],
};

test('every PR_Connect is judged: the one of a transport is the wrapper, the others are not a page\'s destination', () => {
  const found = sitesOf(CONNECTS);
  assert.deepEqual(found, Object.fromEntries(Object.entries(CONNECT_SITES).map(([file, [n]]) => [file, n])));
  // The other roads of a connect, which go through a layer's method, are the SOCKS layer's connect to its proxy (the
  // road to the user's proxy, as Mozilla wrote it) and the TLS layer's pass-through to the layer below, which the
  // transport's own connect started.
  assert.match(read('netwerk/socket/nsSOCKSIOLayer.cpp'), /status = fd->lower->methods->connect\(fd->lower, &prProxy, mTimeout\);\n/);
});

test('TCP: every connect of nsSocketTransport2.cpp is StealthConnect, and ConnectContinue only continues it', () => {
  const sock = read('netwerk/base/nsSocketTransport2.cpp');
  const code = codeLines(sock).join('\n');
  assert.equal(code.match(/\bPR_Connect\(/g), null);
  assert.equal(code.match(/\bmethods->connect\(/g), null);
  assert.equal(code.match(/\bStealthConnect\(/g).length, 1);
  assert.equal(code.match(/\bPR_ConnectContinue\(/g).length, 1);
  // The continuation is of a connect that is already started, in the handler of the socket's readiness.
  const ready = body(sock, 'void nsSocketTransport::OnSocketReady(PRFileDesc* fd, int16_t outFlags) {');
  assert.match(ready, /PR_ConnectContinue\(fd, outFlags\)/);
  const init = body(sock, 'nsresult nsSocketTransport::InitiateSocket() {');
  const lines = init.split('\n').filter(l => l.includes('StealthConnect('));
  assert.equal(lines.length, 1);
  assert.ok(lines[0].includes(HOOK));
  assert.match(lines[0], /status = StealthConnect\(this, fd, &prAddr, NS_SOCKET_CONNECT_TIMEOUT\);/);
  // The fact of the exit is the transport's own context, read through the one friend of ours.
  assert.match(read('netwerk/base/StealthIPv6Literal.cpp'), /StealthContextHasIPv6\(aTransport->mOriginAttributes\.mUserContextId\)/);
});

test('UDP: the only nsIUDPSocket created under netwerk/protocol is HttpConnectionUDP\'s, and its guard is the first statement of InitCommon', () => {
  const protocol = Object.keys(sitesOf(/@mozilla\.org\/network\/udp-socket;1|\bNS_UDPSOCKET_CONTRACTID\b|\bPR_OpenUDPSocket\b/g))
    .filter(f => f.startsWith('netwerk/protocol/'));
  assert.deepEqual(protocol, ['netwerk/protocol/http/HttpConnectionUDP.cpp']);
  const udp = read('netwerk/protocol/http/HttpConnectionUDP.cpp');
  assert.equal(codeLines(udp).join('\n').match(/@mozilla\.org\/network\/udp-socket;1/g).length, 1);
  // Both entries to InitCommon (Init and InitWithSocket) run the same function: the creation of the socket is in Init, the
  // adopted socket of a tunnel in InitWithSocket (never refused: the proxy reaches the peer).
  assert.equal((udp.match(/\bInitCommon\(/g) || []).length, 3);
  const init = body(udp, 'nsresult HttpConnectionUDP::InitCommon(nsIUDPSocket* aSocket,');
  const lines = init.split('\n');
  const statements = lines.slice(lines.findIndex(l => l.endsWith('bool isInTunnel) {')) + 1);
  assert.ok(statements[0].includes(HOOK), 'the guard is the first statement');
  assert.equal(statements[0], `  if (StealthUdpPeerRefused(this, aPeerAddr, isInTunnel)) return StealthUdpRefusal(mConnInfo, NS_ERROR_CONNECTION_REFUSED, mErrorBeforeConnect, mSocket);  // ${HOOK}`);
  // Before any use of the socket: the bind is InitWithAddress.
  assert.ok(init.indexOf('StealthUdpPeerRefused(') < init.indexOf('mSocket = aSocket;'));
  assert.ok(init.indexOf('StealthUdpPeerRefused(') < init.indexOf('InitWithAddress('));
  // The refusal is the OS's: ErrorAccordingToNSPR(PR_NETWORK_UNREACHABLE_ERROR).
  assert.match(read('netwerk/base/nsSocketTransport2.cpp'), /case PR_NETWORK_UNREACHABLE_ERROR:[\s\S]*?rv = NS_ERROR_CONNECTION_REFUSED;/);
});

test('DNS: the two lines of the hook change the flags only, before the key takes the family', () => {
  const text = read('netwerk/dns/nsHostResolver.cpp');
  const resolve = between(text, 'nsresult nsHostResolver::ResolveHost(', 'nsAutoCString host(aHost);');
  assert.match(resolve, /nsResolveHostCallback\* aCallback\) \{\n  flags = StealthFlagsFollowSession\(aHost, aOriginAttributes, flags\);  \/\/ STEALTH-HOOK\(network\/doh\)\n  $/);
  const detach = between(text, 'void nsHostResolver::DetachCallback(', 'RefPtr<nsHostRecord> rec;');
  assert.match(detach, /nsresult status\) \{\n  flags = StealthFlagsFollowSession\(host, aOriginAttributes, flags\);  \/\/ STEALTH-HOOK\(network\/doh\)\n  $/);
  // `af` is the parameter of both functions, and the record key is built from it after the hook.
  assert.match(resolve, /uint16_t af,\s+nsResolveHostCallback\* aCallback\)/);
  assert.match(detach, /uint16_t af, nsResolveHostCallback\* aCallback, nsresult status\)/);
  assert.equal((text.match(/= StealthFlagsFollowSession\(/g) || []).length, 2);
  // The key: a lookup and its cancellation build it from the family the hook left, inside the same function.
  for (const [hook, key] of [['StealthFlagsFollowSession(aHost', 'nsHostKey key(host, aTrrServer, type, flags, af,'],
    ['StealthFlagsFollowSession(host', 'nsHostKey key(host, aTrrServer, aType, flags, af,']]) {
    const at = text.indexOf(hook);
    const end = text.indexOf('\n}\n', at);
    const k = text.indexOf(key, at);
    assert.ok(k > at && k < end, key);
  }
});

test('the two sockets ask the one fact; the order of the record of a lookup of the session asks it once; the lookup itself asks none', () => {
  const impl = read('netwerk/base/StealthIPv6Literal.cpp');
  const dns = read('netwerk/dns/StealthSessionResolver.cpp');
  const fact = read('netwerk/base/StealthExitFamily.cpp');
  const readers = [impl, dns].map(text => (codeLines(text).join('\n').match(/StealthContextHasIPv6\(/g) || []).length);
  // Two reads in the socket file (the TCP connect and the refusal of the UDP peer) and one in the resolver of the session. The one in the
  // resolver is inside StealthSessionOrderOfTheExit: the answer of a lookup of the session is ordered by the fact of its exit where it enters
  // the resolver (the IPv4 addresses first on an exit with no IPv6), and the family the lookup asks for stays the caller's. The fact is still the one function.
  assert.deepEqual(readers, [2, 1]);
  const order = body(dns, 'already_AddRefed<AddrInfo> StealthSessionOrderOfTheExit(');
  assert.equal((codeLines(order).join('\n').match(/StealthContextHasIPv6\(/g) || []).length, 1);
  for (const lookup of ['nsIDNSService::DNSFlags StealthFlagsFollowSession(', 'bool StealthLookupGoesToSessionDoH('])
    assert.doesNotMatch(body(dns, lookup), /StealthContextHasIPv6\(/, lookup);
  // The fact is defined once.
  assert.equal((fact.match(/\bbool StealthContextHasIPv6\(/g) || []).length, 1);
});
