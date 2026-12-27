# network/proxy-udp

Category: other, spoof
Prefs: none
Test: gtest StealthPcProxyConfig.*, StealthTcpProxyRoad.*, StealthPcUdpProxyKinds.*, StealthUdpProxyBirth.*, StealthNrSocketBirth.* (dom/media/webrtc/transport/test/gtest), StealthSessionUdpProxy.* (netwerk/test/gtest/TestStealthSocksCredentials.cpp); TestStealthLookupLoadInfo.* (netwerk/test/gtest/TestStealthLookupLoadInfo.cpp, the socket process and the parent replayed in the order of sending, with the control: a constructor without its message has no load info), and TestStealthTRRContext.* (network/doh) for the message of the origin attributes; StealthHttp3Socks.*, StealthNsProxyInfoKinds.*, StealthSocksUdpLayer.* (netwerk/test/gtest/TestStealthHttp3Socks.cpp, the HTTP/3 truth tables and the layer of an HTTP/3 socket, each with its control); the node tests the_udp_of_a_socks5_proxy_is_a_flag_of_its_proxy_info, the_flag_of_the_coherent_udp_has_a_bit_of_its_own, a_peer_connection_of_a_torn_down_window_keeps_its_proxy_config, a_tcp_socket_of_a_peer_connection_is_refused_when_its_proxy_lookup_fails, the_ice_name_is_resolved_in_the_context_of_the_peer_connection (the last three assert the only entry; the second of them also asserts that the channel the swap drops is never opened and that both lookups swap through one function); modules/libpref/test/test_stealth_ice_prefs_locked.py (the only call of the lock); the e2e of invisible_playwright (srflx through the relay, proxy without UDP, TURN over TCP per context, two contexts, HTTP/3); StealthPcUdpRoadDeclared.* (dom/media/webrtc/transport/test/gtest/TestStealthPcUdpRoadDeclared.cpp: the kind of the road is known at the birth of the PeerConnection and equals the kind the lookup makes of the same nsIProxyInfo, in every case, each with its control on the old code, where it is Resolving; the fallback stays Resolving until the lookup answers and its gather waits for the event); node `juggler/tests/the_udp_road_is_declared_where_juggler_decides_it.test.mjs` (the road is declared with the nsIProxyInfo the filter gives a channel to stun.invalid, bypass judged on that name, for the launch and for every context, and the commands answer after the delivery)

## What it does

Behind a SOCKS5 proxy the UDP of WebRTC (STUN, TURN) and of HTTP/3 leaves through the proxy's UDP relay, or does not leave,
and never goes out from the machine's own address. A browser with no proxy is a plain Firefox: nothing here changes it.

Only a SOCKS5 proxy the session measured coherent carries UDP: the core says it in the proxy it declares (`udp`: 'coherent', 'no' or
'unmeasured'), and the Juggler turns it into one flag of the nsIProxyInfo it builds, `nsIProxyInfo::CARRIES_COHERENT_UDP` (1 << 2;
`SessionRoute.udpFlagFor`: SOCKS5 and 'coherent' only). The flag is part of the proxy info's IPC clone, so it reaches the socket
process with the proxy. A "socks" proxy without it, SOCKS4 and HTTP are a router that drops: UDP goes nowhere, never direct. HTTP/3 behind a SOCKS5
road is decided by one predicate born from that flag, so a page and the DoH channel say the same: with the flag HTTP/3 is used, without
it HTTP/3 is not allowed for anybody and the page reads h2 as behind a proxy in a retail Firefox.

The proxy is the one of the document, found by the same lookup Firefox uses for its TCP (ProxyConfigLookup, with the load
info of the page, so the filters of the Juggler answer for the context of the page). The load info is state of ours
(netwerk/ipc/StealthDocumentChannel): the caller sets it on the statement before `ProxyConfigLookup::Create` (`StealthSetLookupLoadInfo`,
"pending"), the first statement of `Create` takes it (`StealthEnterLookupLoadInfo`: pending becomes "active"), and it is read only by that
one call, so a lookup never sees the load info of another; no Mozilla signature carries it. In the parent process, after Mozilla made the
stand-in channel of the lookup, `StealthSwapLookupChannel` replaces it with the channel of the load info when the lookup has one; the channel
Mozilla made is a stand-in nobody opened and nobody opens. In the socket process `ProxyConfigLookupChild::Create` sends the load info in a
message of PSocketProcess, `StealthProxyLookupLoadInfo`, always (empty when empty), right before the constructor of PProxyConfigLookup; the parent parks
it in the slot of the socket process actor (`SocketProcessParent::RecvStealthProxyLookupLoadInfo`) and the first statement of
`RecvPProxyConfigLookupConstructor` takes it (`StealthTakeParkedLookupLoadInfo`). The messages of one protocol arrive in the order they were sent,
the take empties the slot and the next message overwrites it, so a constructor takes the message sent for it and a lookup made in the parent process
in between never reads it. The origin attributes of a DoH request travel the same way in a message of network/doh (`StealthProxyLookupOrigin`). `PcUdpProxy` (netwerk/socket/StealthPcUdpProxy)
keeps the answer for one PeerConnection: no proxy (direct), SOCKS5, or a proxy that carries no UDP (blocked). A lookup that
fails, or a document with no URI, is blocked: it never opens a road around the proxy.

The TCP sockets of a PeerConnection follow the same rule. At the end of `WebrtcTCPSocket::OnProxyAvailable` Mozilla opens the socket plain when the
lookup failed or gave a proxy of a type it does not know; `StealthTcpDirectRefused` (StealthIceResolverContext.cpp) closes it
instead: only the answer "no proxy" opens a plain socket. And a PeerConnection always has a proxy config: Mozilla's
`GetProxyConfig` returns none for a window that was torn down (a detached iframe, a closed popup), and a PeerConnection with no
config has plain sockets and a resolver in the default context. `StealthProxyConfigOf` keeps Mozilla's config when there is one
and otherwise builds it from the principal of the window; when that cannot be done the proxy is forced.

The UDP is decided where a socket is born. `NrSocket::create` (ICE sockets) and `nsUDPSocket::InitWithAddress` (HTTP/3,
`nsUDPSocket::SetSocksProxy`) push the SOCKS UDP layer (netwerk/socket/nsSOCKSUDPIOLayer) when the proxy is SOCKS5. The layer returns at
once: the association (resolve, connect, greeting, auth, UDP ASSOCIATE) is made afterwards on the socket thread, the first
datagrams are held (16 at most) and sent when it is ready, so a candidate is not late. The layer is pushed before the bind (an
AF_INET6 socket is made dual-stack, which a bound one cannot be) and the socket takes its road, an association of the pool
included, only once it is born: after a bind that worked (`StealthBindAndBear` in `NrSocket::create`, `nsSOCKSUDPIOLayerSocketBorn`
after the `PR_Bind` of `nsUDPSocket`). A port the system refuses (in use, or a range Windows keeps for itself) is a socket that is
never born and takes nothing, so the socket born after a run of refused ports finds the ready associations. A proxy without UDP is a router that
drops: what is sent goes nowhere and nothing is received. Datagrams to loopback go direct in every state. In a content
process the UDP sockets of a PeerConnection are refused: they would go out direct.

The SOCKS5 connections of Necko tell the layer's pool the proxy (nsSOCKSIOLayer), so an association is warm when the first
socket asks for it. The sockets of the PeerConnections are made in the socket process, which opens no SOCKS5 connection of Necko's, so the
parent also tells it: one message, `PSocketProcess::StealthWarmSocksUdp` (host, port, user, pass), at most once per proxy and per socket
process and only for a proxy measured coherent, whose receiver (`SocketProcessChild::RecvStealthWarmSocksUdp`) calls the same
`nsSOCKSUDPIOLayerWarm`. Endpoint and credentials travel in this message only. TURN over TCP and the lookup of `ProxyConfigLookup` swap their channel through one function
(`StealthSwapChannelOfLoadInfo`, netwerk/ipc/StealthDocumentChannel), which only makes the channel of the load info
(`StealthNewChannelOfLoadInfo`) and replaces the old one in the caller's pointer.

HTTP/3 through SOCKS5: `StealthRoadCarriesHttp3` (StealthHttp3Socks.cpp) is the one predicate. For a SOCKS5 proxy it is true only with
`CARRIES_COHERENT_UDP`; for any other proxy, direct or none, it returns Mozilla's answer. On a road that carries UDP the h3 Alt-Svc is kept, the
host name is resolved (QUIC needs the address) and the socket carries the proxy. On a road with no UDP HTTP/3 is not allowed: the h3 Alt-Svc is
ignored, the mapping and the DoH channel (`NS_HTTP_DISALLOW_HTTP3`) go Mozilla's path for "HTTP/3 not allowed", and no QUIC attempt is made, so
nothing waits for a lost handshake before the answer comes over h2. A SOCKS5 connection that is not HTTP/3 never reaches the UDP socket; if
a UDP socket of a SOCKS5 connection is opened without the flag it fails (`StealthSocksProxyOfUdpSocketFailed`) instead of leaving direct (how that failure reaches a Happy Eyeballs attempt: network/ipv6-literal).
The drop of the datagrams of a road with no UDP stays for WebRTC. neqo's own I/O
writes on the OS handle and would never reach the layer, so a SOCKS5 connection uses Firefox's own NSPR path
(`Http3Session::Init`, `mUseNSPRForIO`) and `nsUDPSocket::GetFileDescriptor` gives -1 for a socket that has the layer: nothing can
write on its handle by another road. An IPv6 destination goes through an IPv4 relay (the family that counts is the socket's; RFC 1928
allows a destination of any family), and a plain socket asked whether the layer failed answers no. An association that cannot
start (no socket transport service) is not a refusal of the proxy: it does not tell the pool, which would take the lock the caller
holds. The proxy of a PeerConnection is the context's, not the page address's: the lookup asks about a public https address with the
document's load info, so a page on the loopback, a `file:`, a `data:` or a document with no address follows the context's proxy.

The kind of a PeerConnection's road is known when the PeerConnection is born (netwerk/socket/StealthPcUdpRoad). It is decided where Juggler
decides the proxy of a road: `Browser.setBrowserProxy` and `Browser.setNoBrowserProxy` for the launch (the road of context 0 and of every
context with no proxy of its own), and `setProxy` of a context that has a proxy of its own. The answer is the one the lookup above gave:
the record that applies to `stun.invalid` (its bypass list judged on that name, as the lookup judged it), as the same nsIProxyInfo the
filter gives a channel (`newProxyInfoFor`), or no record, which is no proxy while `network.proxy.type` is the engine's own 0. The parent
makes the kind of it with the same `PcUdpProxy::KindFor` and hands it to the process that makes the ICE sockets (the message
`PSocketProcess::StealthDeclareUdpRoad`, or a table of the parent when the parent makes them); the command answers after the delivery, in
one `Promise.all` with the confirmation of the DoH of the road. A PeerConnection born after it takes the entry of its context, else the entry of the
launch (`StealthPcUdpProxyLookup`), so its kind is never Resolving. The promise of the delivery has a last resort for a socket process that never
answers, `kStealthPcUdpRoadLastResortMs` (the time nICEr's STUN client takes, with its default schedule, to give up on a silent server); a
refused message resolves it at once.

The fallback: a road whose proxy does not come as a record (no record while `network.proxy.type` is not 0: the system's settings, a PAC,
a manual list, WPAD), or a socket process born after the declarations (it crashed), has no entry. Its PeerConnection asks the lookup above
as before, and only then, when the gather starts while the kind is still Resolving, the gather waits for the event that the kind is known
(`PcUdpProxy::WhenKnown`), never for a time: the guard of `NrIceCtx::StartGathering` (dom/media/webrtc/transport/StealthIceGatherWait.h)
puts it off and starts it again on the socket thread. A declared road never waits.

## Hooks in Mozilla files

Every hook is one line with the marker, in a form of the contract; the explanations are here and next to our functions.

- `dom/media/webrtc/jsapi/PeerConnectionImpl.cpp`: Mozilla's initializer inside one call of `StealthProxyConfigOf` (network/doh, StealthIceResolverContext.h),
  `auto proxyConfig = StealthProxyConfigOf(mWindow.get(), mForceProxy, GetProxyConfig());` (a wrap of the expression: the window and the flag are the
  PeerConnection's private fields, passed in front of Mozilla's expression), and one include in a block of ours.
- `dom/media/webrtc/transport/ipc/WebrtcTCPSocket.{h,cpp}`: Mozilla's `OpenWithHttpProxy` and `AsyncResolve` are as Mozilla wrote them. Three anchors call into
  `ipc/StealthWebrtcTcpSocket.h` through its one friend (`StealthWebrtcTcpSocketAccess`, a `friend struct` line in the class). In `DoProxyConfigLookup`, after Mozilla's check of the
  channel it made, `if (StealthSwapTcpLookupChannel(this, channel, &rv)) return rv;` swaps it for the channel of the load info of the document (`StealthSwapChannelOfLoadInfo`,
  with the proxy flags the lookup is asked with, computed inside the friend): the proxy filters see the context of the page and not context 0, and the channel Mozilla made is never opened.
  At the end of `OnProxyAvailable`, after the dispatch on the proxy type, `if (StealthTcpSocketRefusesDirect(this, aResult, aProxyinfo)) return NS_OK;` (a failed lookup or an unknown
  type is refused, only "no proxy" opens the socket plain; a guard on top would have to copy the list of proxy types). In `OpenWithoutHttpProxy`, after Mozilla parsed the
  local address, `StealthTcpSocketBorn(this, &prAddr);` (the name context of the transport and the wildcard bind address; marker of fingerprint/webrtc/declared-network).
- `dom/media/webrtc/transport/nr_socket_proxy_config.{h,cpp}`: `UdpProxy()` and the member `mUdpProxy` (the last line of the `Private` block: the aggregate initialisation
  needs `mProxyConfig` first, a declared exception), and the lookup started where the `Private` is made: Mozilla's `new Private({aProxyConfig})` inside
  `net::StealthPcUdpProxyOf(aProxyConfig, <it>)` in the initialiser of `mPrivate` (a wrap of the expression, netwerk/socket; it starts the lookup on the new `Private`
  and hands it back, and the lookup has to start before the first socket of the gather asks for the proxy).
- `dom/media/webrtc/transport/nr_socket_prsock.{h,cpp}`: the NrSocket has the proxy config of its PeerConnection (the member `mProxyConfig`); Mozilla's two
  `new NrSocket()` in `CreateSocket` (parent and socket process) are `new StealthNrSocket(config)`, the class of fingerprint/webrtc/declared-network,
  whose constructor sets it; `StealthUdpProxyAttachRefused(fd_, mProxyConfig)` in `create`
  right after the socket is opened (the layer is pushed before options and bind; a refused layer is R_INTERNAL: the socket must not exist); `StealthPRBind` for Mozilla's
  `PR_Bind` (a call wrap: the bind with its test seam, and the birth of the socket after a bind that worked); and `if (config) ABORT(R_REJECTED);` in the content-process
  branch of `CreateSocket` (a UDP socket of a PeerConnection made there would go out direct; the socket is made where the proxy is known and the layer can go on).
- `netwerk/base/nsUDPSocket.{h,cpp}`: the include of `nsIProxyInfo.h`, the declaration of `SetSocksProxy` (the override of the method of `nsIUDPSocket`), the member `mSocksProxy` and the three hooks of
  `InitWithAddress` and `GetFileDescriptor`, calls into `nsSOCKSUDPIOLayer.h` with the field of the socket (`StealthSocksUdpLayerFailed` after the open, `StealthSocksUdpBorn` after the bind,
  `StealthSocksUdpHasNoHandle` after the assertion of `GetFileDescriptor`); `nsUDPSocket::SetSocksProxy` is defined in `netwerk/socket/StealthPcUdpProxy.cpp`; `StealthHttp3Socks.cpp` calls it on the socket
  `HttpConnectionUDP::Init` creates (outside a tunnel the socket of an HTTP/3 connection is the engine's own `nsUDPSocket`). `nsIProxyInfo.idl`: the flag `CARRIES_COHERENT_UDP`, a value of ours in a slot of Mozilla's numbered space (a declared exception: the Juggler reads it
  by name; the node test the_flag_of_the_coherent_udp_has_a_bit_of_its_own fails if another constant takes the bit).
- `netwerk/base/nsIUDPSocket.idl`: the forward declaration of `nsIProxyInfo` and the `[noscript]` method `setSocksProxy`. It is a method of the interface because
  `nsIUDPSocket` has a second implementer, `Http3ConnectUDPStream`, which answers `NS_ERROR_NOT_IMPLEMENTED`: the caller needs no cast to the class of the socket.
- `netwerk/protocol/http/{AlternateServices,DnsAndConnectSocket,Http3Session,HttpBaseChannel,HttpConnectionUDP}.cpp`: the HTTP/3 gates, each a call into `StealthHttp3Socks.h` with
  Mozilla's expression as an argument (`StealthProxyAllowsHttp3`, `StealthHttp3ThroughSocks5`, `StealthSocksResolvesHost`, `StealthUseNsprForSocksUdp`,
  `StealthSocksProxyIsHttp3Capable`, each reading `StealthRoadCarriesHttp3` instead of the proxy type) or an anchor in `InitCommon` after the TRR block
  (`StealthSocksProxyOfUdpSocketFailed`). The two places where Mozilla decides HTTP/3 for the DoH server read the same predicate:
  `TRRServiceBase::CreateConnInfoHelper` (`http3Allowed`, netwerk/dns/TRRServiceBase.cpp) and `TRRServiceChannel::SetupTransaction`
  (`NS_HTTP_DISALLOW_HTTP3`, through `StealthRoadBlocksHttp3`, its negation).
- `netwerk/socket/nsSOCKSIOLayer.cpp`: one call that warms the pool (`nsSOCKSUDPIOLayerWarm`, which judges the version and the flag of the proxy itself); and the include block of ours.
- `netwerk/ipc/PSocketProcess.ipdl`, `SocketProcessChild.h`: the message `StealthWarmSocksUdp` and its receiver (defined in `netwerk/socket/nsSOCKSUDPIOLayer.cpp`);
  `SocketProcessChild.cpp` is Mozilla's.
- The load info of the lookup (and, tagged network/doh, the origin attributes of a DoH request) goes with the lookup in two messages of ours, with no parameter in a Mozilla signature
  and no Mozilla line rewritten. `PSocketProcess.ipdl`: `StealthProxyLookupLoadInfo` (this folder) and `StealthProxyLookupOrigin` (network/doh), parent-bound, declared after
  `PProxyConfigLookup`; one message per folder, so that each marker names its owner. `ProxyConfigLookup.cpp`: `StealthEnterLookupLoadInfo();` as the first statement of `Create`
  and, after Mozilla's channel creation in `DoProxyResolve`, `if (StealthSwapLookupChannel(mURI, mProxyResolveFlags, channel, &rv)) return rv;`.
  `ProxyConfigLookupChild.cpp`: `StealthSendLookupLoadInfo(socketChild);` right before Mozilla's `SendPProxyConfigLookupConstructor` (the one sender of the constructor).
  `SocketProcessParent.{h,cpp}`: the declaration of `RecvStealthProxyLookupLoadInfo` (defined in `StealthDocumentChannel.cpp`, it parks the load info) and
  `StealthTakeParkedLookupLoadInfo(this);` as the first statement of `RecvPProxyConfigLookupConstructor`. `ProxyConfigLookup.h`, `ProxyConfigLookupParent.*` and
  `ProxyConfigLookupChild.h` are Mozilla's. The includes are in a block of ours.
- `toolkit/xre/nsAppRunner.cpp`: `StealthLockIcePrefs()` right after `mDirProvider.InitializeUserPrefs()` (an anchor: the lock has to see the user values) and an include in a block
  of ours; `toolkit/xre/moz.build` lists `StealthIcePrefs.cpp`.
- `moz.build` of netwerk/ipc, netwerk/socket, netwerk/protocol/http: our sources and headers, one line each after the closing bracket (`StealthDocumentChannel.{h,cpp}` in netwerk/ipc).

## Our own files

- `netwerk/socket/nsSOCKSUDPIOLayer.{h,cpp}` (the layer, its pool, and the three functions of the HTTP/3 socket; the identity of the pool of a SOCKS5 proxy is the struct
  `PcUdpSocks5Info` itself, host, port, user and password, in memory only and never logged), `netwerk/socket/StealthPcUdpProxy.{h,cpp}` (the proxy of a
  PeerConnection, that struct, `StealthIsSocks5`, `nsUDPSocket::SetSocksProxy`, the lookup of `NrSocketProxyConfig`), `netwerk/ipc/StealthDocumentChannel.{h,cpp}` (the channel of a
  document's load info), `dom/media/webrtc/transport/nr_stealth_proxy_udp.h` (the rule at the birth of a socket), `dom/media/webrtc/transport/ipc/StealthWebrtcTcpSocket.h` (the
  three functions of the TCP socket and their friend), `netwerk/protocol/http/StealthHttp3Socks.{h,cpp}` (HTTP/3 through SOCKS5), `toolkit/xre/StealthIcePrefs.{h,cpp}` (the lock of the two ICE prefs `network.process.enabled` and
  `media.peerconnection.mtransport_process`).

- `netwerk/test/gtest/stealth.build`, the list of the gtests of the engine's own network code (the SOCKS5 UDP layer and its pool, the DoH context, the session
  resolver, the IPv6 literal rule and the others). One line of Mozilla's `netwerk/test/gtest/moz.build` includes it, so a new test of the network line adds a
  line there and none in a file of Mozilla.

## Copies of Mozilla code

- `STEALTH-MIRROR(webrtc-tcp-proxy-channel)`: `StealthNewChannelOfLoadInfo` (netwerk/ipc/StealthDocumentChannel.cpp) makes the channel
  as `WebrtcTCPSocket::OpenWithHttpProxy` does (load info from the arguments, the same security flags and content policy type). It cannot be
  Mozilla's function: that one builds the channel of a TURN server and opens a CONNECT, this one makes a channel for a lookup.

## Shape

chosen: hooks=69 files=32 removed=12 conflicts=0; keep setSocksProxy out of nsIUDPSocket.idl and cast to nsUDPSocket in our code: hooks=67 files=31 removed=12 conflicts=0; our proxy config written into NrSocket through a friend: hooks=70 files=32 removed=12 conflicts=0; why the cast is not safe by type, and the two `new` lines make our class without a friend.

The first other shape drops the two lines of netwerk/base/nsIUDPSocket.idl and declares the method on nsUDPSocket only. nsIUDPSocket has a
second implementation in Firefox, Http3ConnectUDPStream (netwerk/protocol/http/Http3ConnectUDPStream.h), and HttpConnectionUDP::InitCommon
holds the socket as nsIUDPSocket: a static_cast to nsUDPSocket is right only while no caller reaches it with the tunnel stream. The two
`new` lines of `NrSocketBase::CreateSocket` are shared with fingerprint/webrtc/declared-network, one hook each: its class takes the proxy
config in its constructor.
