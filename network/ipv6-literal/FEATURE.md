# network/ipv6-literal

Category: other
Prefs: none (the fact is the exit's, per context: the launch's declaration v4=...;v6=0|1 of STEALTHFOX_WEBRTC_NETWORK, and for a context with a proxy of its own the entry of its id in network.trr.stealth.roads, which Juggler writes: network/doh; no engine code writes network.dns.disableIPv6)
Test: StealthDeclaredNetwork.* (netwerk/test/gtest/TestStealthIPv6Literal.cpp: AnIPv6LiteralFailsLikeAHostWithNoIPv6Route,
NothingIsBlockedWhileIPv6IsDeclared, AnAddressThatIsNotIPv6OrIPIsLeftAlone, TheConnectFailsWithTheRealErrorAndSendsNothing, TheSameConnectIsNotRefusedWhileTheExitHasIPv6,
AnIPv4MappedLiteralFailsLikeWindowsWhateverTheDeclaration, AnIPv4MappedAddressIsLeftAloneBehindASocksProxy, TheAddressOfAnHttpProxyIsNotJudged, AnIPv6DestinationBehindASocksProxyIsUnreachableWhenTheExitHasNoIPv6, ARefusedDestinationBehindASocksProxyFailsAsWhenTheProxyRefusesIt, ADirectConnectToAMappedLiteralFailsAndSendsNothing,
AnHttp3PeerOnIPv6IsRefusedWhenTheExitHasNoIPv6; TestStealthExitFamily.cpp: TheExitOfAContextIsTheProxysOrTheLaunchs, OnlyAnIdIsAContextsOwnProxy, TheFactOfTheLaunchIsTheDeclarationsAndRetailWithout,
TheContextIsReadFromTheRoadsPref, TheAddressAConnectionTakesIsTheFirstOfTheRecordOfAFamilyTheExitHas, TheExitFamilyFirstIsAStablePartition,
ALookupOfTheSessionOnAnExitWithoutIPv6FinishesWithTheIPv4AddressesFirst, OnAnExitWithIPv6TheOrderOfTheRecordStays, ALookupThatIsNotTheSessionsKeepsItsOrder,
ARecordOfOnlyIPv6AddressesKeepsItsOrderAndTheUdpSocketRefusesItsFirstAddress; TestStealthExitOfAContext.cpp: AContextWithAProxyOfItsOwnTakesTheExitOfItsProxyNotTheLaunchs, the connect of a real socket transport: one whose proxy has an exit with IPv6 reaches the layer under the socket, one whose exit has none is refused before it;
the suite name is the one already in the default gtest filter of the candidate); TestStealthRefusedUdp.cpp, same suite: ARefusedIPv6PeerLeavesNothingOfTheAttempt, AnAttemptAbandonedBeforeTheRefusalArrivesIsFreed, ASocksRoadWithNoHttp3LeavesNothingOfTheAttempt,
TheNextAddressStartsWhenTheRefusalArrivesAndNotOnTheTimer, WithNoHappyEyeballsARefusedUdpPeerStillFailsAtTheStart; the node tests
juggler/tests/ipv6_literal_fails_like_a_host_with_no_ipv6_route.test.mjs (the only entries of the connect and of the UDP socket, the one reader of the fact, and the order of the record of a lookup of the session: the hook line, its place before `different_rrset` and `network.dns.preferIPv6`, and the one rule of the family written once and called by the order and by the CONNECT), juggler/tests/ipv6_is_one_fact_of_the_declared_network.test.mjs (the resolver reads the fact once, inside `StealthSessionOrderOfTheExit`, and never to choose what a lookup asks) and
juggler/tests/an_ipv6_destination_has_one_entry_per_road.test.mjs (every site that opens a socket is judged: a new one fails there); the wrapper e2e
wrapper:tests/test_ipv6_literal_connect_e2e.py::test_an_ipv6_literal_behind_socks_is_refused_locally_when_the_exit_has_no_ipv6; the wrapper e2e
`wrapper:tests/test_a_proxy_reached_over_ipv6_behind_an_exit_without_ipv6_e2e.py::test_the_page_goes_out_through_a_proxy_reached_over_ipv6` (the road to the proxy is not judged); the wrapper's dual-stack case `e4-v6off` (`tests/_dualstack_matrix.py`, run by `wrapper:tests/test_dualstack_matrix_e2e.py::test_every_cell_reads_what_retail_reads_or_its_difference_is_declared`): a client declared without IPv6 visits a name with an IPv6 hint and connects as the retail client does on an IPv4-only network; it proves the hook `StealthUdpPeerRefused` of `HttpConnectionUDP.cpp`

## What it does

Whether the exit of a browser context has IPv6 is one fact, read where the retail browser gets the answer from the OS: the connect of a TCP socket, the bind of the UDP socket of HTTP/3 and the
address a connection takes from a DNS record (`netwerk/base/StealthExitFamily.{h,cpp}`). Two sources, by what the context is. A context with a proxy of its own (its decimal id has an entry with a kind of proxy in
`network.trr.stealth.roads`, the registry Juggler writes; the entry `*` is the proxy of the launch, no context's own) has the fact of the exit of that proxy: IPv6 when its entry has the token
`v6` (the core measures the exit; Juggler writes the entry). Any other context goes out with the launch, and the fact of the launch is the `v6` of the declaration
(`StealthLaunchExitHasIPv6`: the parser's own answer, `nr_stealth_declared_has_ipv6`; true without a declaration, so a browser run by hand is a retail one, and in a build without WebRTC). The IPv4 of the exit of the
launch is a fact of its own, apart from the declared network of WebRTC (`STEALTHFOX_WEBRTC_NETWORK`): the variable `STEALTHFOX_EXIT_HAS_NO_IPV4`, which the core writes, is `1` when that exit has
no IPv4, and absent or any other value means it has IPv4; it is read once for the process (`StealthLaunchExitHasIPv4`, `StealthLaunchHasIPv4From` of the environment). No pref is the
shared fact: a pref is read by the DNS family only, and Happy Eyeballs takes IPv6 addresses from the `ipv6hint` of an HTTPS record, so only the refusal at the connect and at the bind covers every road.

A DNS lookup asks for A and AAAA as the retail does, whatever the exit has (it reads no fact of the exit to choose what it asks); the fact meets the answer: the record a lookup of the session finishes with is ordered by it and the connection takes its address by it (below). But `nsHostResolver::FromIPLiteral` hands `http://[2001:db8::1]/` straight to the
socket, with no lookup, and the host's own route would decide. Every TCP connection the browser opens (pages, fetch, XHR, WebSocket, Happy Eyeballs, DoH)
passes `nsSocketTransport::InitiateSocket`, where the transport's `PR_Connect` is replaced by `StealthConnect`. The fact of the exit is about destinations,
never about the road to the user's own proxy: a connection whose address is an HTTP or HTTPS proxy is not judged, and the SOCKS layer's own connect to its
proxy stays Mozilla's line. With no IPv6 at the exit, a routable IPv6 destination fails with `PR_NETWORK_UNREACHABLE_ERROR` (WSAENETUNREACH), the unspecified
and multicast ones with `PR_ADDRESS_NOT_AVAILABLE_ERROR`, and nothing is sent; both become `NS_ERROR_CONNECTION_REFUSED` as on Windows. A destination behind a
SOCKS proxy is judged by the same route rule; `::1` and link-local addresses are left alone. A direct connection to an IPv4-mapped literal (`::ffff:0:0/96`)
fails with `PR_ADDRESS_NOT_AVAILABLE_ERROR` whatever the exit has (a Windows socket with `IPV6_V6ONLY` does), on every OS.

The exit is the transport's own context: the transport reads its `mOriginAttributes.mUserContextId` through the one friend of ours.

The UDP socket of HTTP/3 has the same rule at its own birth. `HttpConnectionUDP::InitCommon`, for both entries (`Init`, which creates the socket, and `InitWithSocket`, the adopted socket of a tunnel, never refused:
the proxy reaches the peer), starts with the guard `StealthUdpPeerRefused`: a direct connection (no proxy, not inside a tunnel) to a routable IPv6 peer, when the exit of the user context of its connection info has no IPv6, fails
before the socket is kept or bound with `NS_ERROR_CONNECTION_REFUSED` (the answer of `ErrorAccordingToNSPR` for the OS's refusal). The class is the one the TCP rule
answers with "no route": loopback, link-local, IPv4-mapped, multicast and the unspecified address are not refused, and IPv4 never is. With an exit that has IPv6 nothing here changes the connection.
The peer is the first address of the record (`HttpConnectionUDP::Init`, HttpConnectionUDP.cpp:265, Mozilla's line), and the record of a lookup of the session on an exit with no IPv6 has its IPv4 addresses first (below), so
the guard meets an IPv6 peer there only when the record has no IPv4 address (an IPv6 literal, a name with only an AAAA record), which keeps its order and is refused: the gtest
`StealthDeclaredNetwork.ARecordOfOnlyIPv6AddressesKeepsItsOrderAndTheUdpSocketRefusesItsFirstAddress` runs that case.

A refusal of the UDP peer never happens inside `Start()` of a Happy Eyeballs establisher. An establisher that fails there is not put in the attempt's table and nothing runs its completion callback, which holds the establisher
itself, the attempt, the request and the window: they would stay alive for ever. So with Happy Eyeballs on, `StealthUdpRefusal` (the value `InitCommon` returns for the peer rule and for the SOCKS5 road with no HTTP/3, network/proxy-udp)
lets the connection be created, keeps the reason in `mErrorBeforeConnect` and drops the socket, never bound; `StealthUdpRefusedActivate`, the guard at the head of `HttpConnectionUDP::Activate`, closes the transaction with that reason
in the next turn of the socket thread. The attempt takes the failure like any other, starts the next address at once and frees what it holds; HTTP/3 is not excluded for the origin. With Happy Eyeballs off nothing holds a callback and the
reason is the result of `Init`, as before.

The rule of the family of an address is written once, in `netwerk/base/StealthExitFamily.{h,cpp}`, and everything that takes an address from a DNS record calls it:

- `StealthExitHasFamilyOf(addr, exitHasIPv6)` (StealthExitFamily.cpp:69-71): an address is one the exit can reach when the exit has IPv6 or the address is IPv4, as a host with no IPv6 route reaches no IPv6 address. Pure.
- `StealthExitFamilyFirst(addrs, exitHasIPv6, &out)` (:73-96): the addresses the rule accepts first, the others after them, each in the order it came in (a stable partition); it writes `out` and returns true only when the order changes. Pure.
  The resolver of the OS on a host with no IPv6 route gives the IPv4 addresses first, while the DoH of the session merges its A and AAAA answers with the IPv6 addresses first (`merge_rrset`, TRRQuery.cpp:19-38). Its one caller is
  `StealthSessionOrderOfTheExit` (netwerk/dns/StealthSessionResolver.cpp:258-277, owned by network/doh): for a lookup of the session (TRR-only, no server of its own, a context with a proxy) on an exit with no IPv6, it gives the record
  with the IPv4 addresses first as a new `AddrInfo`, where the complete answer enters the resolver (the one line after `RefPtr<AddrInfo> newRRSet(aNewRRSet);` in `nsHostResolver::CompleteLookupLocked`, nsHostResolver.cpp:1520, before Mozilla compares the answer with the record, stores it and orders it by
  `network.dns.preferIPv6`). A lookup that is not the session's, an exit with IPv6, a record of fewer than two addresses and a record already in that order are returned as they are. This is the one place of the resolver that reads
  the fact (`StealthContextHasIPv6`, by the context of the lookup); the family a lookup asks for is never changed.
- `StealthNextAddrOfTheExit(record, port, exitHasIPv6, &addr)` (:98-111): the first address of the record, from where its iterator stands and in the order of the record, that the rule accepts. The record is walked with Mozilla's `GetNextAddr`
  (its order and its iteration, its blocklist included). `NS_OK` with the address; when the record gave addresses and none is accepted, `NS_ERROR_CONNECTION_REFUSED`, as the retail refuses a name that has only an AAAA record on a host with no IPv6;
  when it gave none, the error `GetNextAddr` returned. Its one caller is `ChooseConnectAddress` (netwerk/protocol/http/StealthConnectTarget.cpp:142-157, the call at :144, with the user context of the connection info at :168), which names the address in the CONNECT of a tunnel
  through an HTTP or HTTPS proxy (network/doh); the refusal is returned as it is and any other failure is `NS_ERROR_UNKNOWN_HOST`.

## Hooks in Mozilla files

- `netwerk/base/nsSocketTransport2.cpp`:
  - the include of `StealthIPv6Literal.h`, in our block after Mozilla's includes (after the keepalive includes);
  - in `InitiateSocket`, the connect line: `status = StealthConnect(this, fd, &prAddr, NS_SOCKET_CONNECT_TIMEOUT);` is Mozilla's
    `PR_Connect(fd, &prAddr, NS_SOCKET_CONNECT_TIMEOUT)` statement with the called function replaced by ours and the transport, `this`,
    added in front: same statement, same assignment to `status`, Mozilla's arguments in place, no local, and `PR_GetError()` on the next
    line reads our error or `PR_Connect`'s own. The call cannot stay `PR_Connect` in the hook line: nothing may be sent when the
    destination is refused, and `fd` and `prAddr` are born in the middle of the function, so a guard at its head is impossible.
    The overload `StealthConnect(nsSocketTransport*, PRFileDesc*, const PRNetAddr*, PRIntervalTime)` reads the fields of the
    transport through one friend of ours (`StealthSocketTransportAccess`, in `StealthIPv6Literal.cpp`: the address, the two proxy fields, and the user context of the transport's origin attributes, whose fact it asks
    of `StealthContextHasIPv6`) and calls the overload
    `StealthConnect(const NetAddr&, bool aProxyTransparent, const nsACString& aProxyHost, bool aExitHasIPv6, PRFileDesc*, const PRNetAddr*,
    PRIntervalTime)`, which takes the target the way the transport knows it: transparent and with a proxy host means `mNetAddr` is the
    destination of a SOCKS connection (`kBehindSocksProxy`, judged by the route rule); a proxy host on a transport that is not transparent is the address of an HTTP or HTTPS proxy and goes to `PR_Connect` unjudged; no proxy host is `kDirect`. It then calls the
    6-argument `StealthConnect` that takes the target and the fact of the exit, which the gtests also use.
- `netwerk/base/nsSocketTransport2.h`: the one line `friend struct StealthSocketTransportAccess;` in the class, after
  `friend class nsSocketInputStream;`.
- `netwerk/protocol/http/HttpConnectionUDP.cpp`: the include of `StealthIPv6Literal.h`, in our block after the include of network/proxy-udp (registration), and the guard
  `if (StealthUdpPeerRefused(this, aPeerAddr, isInTunnel)) return StealthUdpRefusal(mConnInfo, NS_ERROR_CONNECTION_REFUSED, mErrorBeforeConnect, mSocket);` as the first statement of `InitCommon`, before `mSocket = aSocket;` and every bind (a guard, with the value it returns), and the guard
  `if (StealthUdpRefusedActivate(mConnInfo, !!mHttp3Session, mErrorBeforeConnect, trans)) return NS_OK;` as the first statement of `Activate`. `InitCommon`
  is the one function both entries run, and this file holds the one `nsIUDPSocket` of `netwerk/protocol` (the node test asserts both).
- Hooks of this feature in files another folder owns (a file has one owner): `netwerk/base/moz.build` (one line, `UNIFIED_SOURCES += ["StealthExitFamily.cpp",
  "StealthIPv6Literal.cpp"]`, after the list of Mozilla's sources) and `netwerk/test/gtest/moz.build` (network/proxy-udp). Their lines are tagged
  `STEALTH-HOOK(network/ipv6-literal)`.

## Our own files

- `netwerk/base/StealthExitFamily.{h,cpp}` (the fact of the exit of a context: the entry of a context in the roads pref, read with `StealthRoadFrom` (network/route), the launch; and the rule of the family of an address: `StealthExitHasFamilyOf`, `StealthExitFamilyFirst`, `StealthNextAddrOfTheExit`),
  `netwerk/base/StealthIPv6Literal.{h,cpp}` (the connect rule, the UDP peer rule and how its refusal reaches the attempt, the hooks' functions),
  `netwerk/test/gtest/{TestStealthIPv6Literal,TestStealthExitFamily,TestStealthExitOfAContext,TestStealthRefusedUdp}.cpp`,
  `juggler/tests/ipv6_literal_fails_like_a_host_with_no_ipv6_route.test.mjs` (it asserts the single entry: the one connect of
  `nsSocketTransport2.cpp` is the wrapper on the marked line, the friend is the one line of the class, the choice of target is
  in `StealthIPv6Literal.cpp`, the guard of the UDP socket is the first statement of `InitCommon`, and the fact is read by one file from the two lists and the launch, never from a DNS pref),
  `juggler/tests/an_ipv6_destination_has_one_entry_per_road.test.mjs` (every site of netwerk, dom and security/manager/ssl that opens a socket or creates a transport is judged, so a new road to a destination fails there).

## Shape

chosen: hooks=7 files=4 removed=1 conflicts=0; network.dns.disableIPv6 set from the exit's fact: hooks=0 files=0 removed=0 conflicts=0; why an address written as a literal never passes the resolver, and the pref is one value for every context.

The other shape is a pref and no file of Mozilla: nsHostResolver would drop the AAAA records, with nothing in nsSocketTransport2.cpp or HttpConnectionUDP.cpp.
A page that requests an IPv6 literal would still have it reach nsSocketTransport::InitiateSocket and go to the exit, where a machine with no IPv6 route fails with a network unreachable error.
A context with a proxy of its own would read the fact of another exit.
