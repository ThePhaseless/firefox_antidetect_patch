# fingerprint/webrtc/declared-network

Category: build, other, spoof
Prefs: none; the declaration is the environment variable STEALTHFOX_WEBRTC_NETWORK, read where the interfaces are enumerated
Test: StealthDeclaredNetwork.* (dom/media/webrtc/transport/test/gtest/TestStealthDeclaredNetwork.cpp and TestStealthDeclaredNetworkBirth.cpp: the default address with no
socket made; the host ports of a connection through nr_socket_local_create; a closed host socket gives its port back; the responder on the loopback answers a query for a
name it registered); StealthExitReflex.* (TestStealthExitReflex.cpp, in the suite list of the candidate: the host IPv6 address of the list is the address of the exit that
the road of its context carries, with its controls: a context without IPv6, an exit that carries no UDP, a road with no address, a link-local address); the cargo tests
mdns_service::stealth_tests::stealth_responder_on_the_loopback_hears_its_own_query and stealth_the_first_interface_of_the_list_is_the_one_set_on_the_socket;
wrapper:tests/test_declared_host_network_e2e.py::test_two_connections_on_one_page_connect_in_the_time_of_retail (two connections on one page connect in under the
responder's first retry: the hooks of `StunAddrsRequestParent.cpp` and `lib.rs` make the responder start on the loopback and hear itself); the mtransport unit tests gather
on a declared adapter (test/gtest_utils.h, test/nr_stealth_test_network.h); the node tests juggler/tests/ipv6_is_one_fact_of_the_declared_network.test.mjs and
juggler/tests/the_host_network_is_read_nowhere_and_ports_are_the_connections.test.mjs (the only entries of the host reads and the guard of the IPv6 host address)

## What it does

The network WebRTC gathers on is declared by the core, never read from the host.

- The declaration is `v4=<private IPv4 of a LAN>;v6=<0|1>`, exactly two fields: a `p6` or a third field is malformed. IPv6 is not an address the core declares: it is a fact of
  the exit (`v6`), and the address is the one the road carries (`v6:<address>`, measured once by the core).
- R1, the interfaces. `nr_stun_get_addrs` returns the declared adapter: one private IPv4 address of a LAN (RFC 1918) and, with `v6=1`, an IPv6 entry on the same adapter
  that is a placeholder for the address of the exit: the unspecified address `::`, flag TEMPORARY (a retail Windows PC keeps the temporary address, RFC 4941), with
  the adapter's name, type and speed, made in one place (`nr_stealth_ipv6_placeholder`). The list of the launch is the list of the contexts that have no road of their own;
  the list of a context that has one is derived from its road (see the IPv6 host address). The placeholder never reaches a page: the context that gathers replaces it (see the IPv6 host address) or drops it. Without a declaration, or with one that does
  not parse, there is no interface and an error in the log: never a fallback to the host. The OS enumerators (addrs-win32,
  addrs-netlink, addrs-netlink-wireless, addrs-bsd) are in the tree and built as in the tag, and nothing calls them:
  `nr_stun_get_addrs` asks `nr_stealth_declared_addrs` where Mozilla calls `stun_getaddrs_filtered` (its memset and its log loop
  run as Mozilla's). The node test asserts that no source names `stun_getaddrs_filtered` but the enumerators, and that no other
  source of the transport tree reads the adapters of the host.
- The IPv6 host address is the address of the exit. On a retail Windows PC it is the public temporary address of the adapter, and the server reflexive address of the same
  exit equals it (nICEr prunes that one with the permission). The engine has no adapter to read, so it takes the address of the exit where it is born once: in the core's measurement
  of the exit over TCP, which the road carries (`road.exit.v6`, the token `v6:<address>` of the roads pref, `StealthContextIPv6Of`, network/ipv6-literal:
  the road of the context's own proxy, else the entry `*`). The first statement of `nr_ice_set_local_addresses` is the guard `nr_stealth_exit_addrs_guard` (nr_stealth_addrs.h): it makes the list
  the PeerConnection of the context gathers on, with the IPv6 entry a fact of the road of that context (`StealthContextHasIPv6`): with IPv6 on the road the placeholder is there, added
  after the IPv4 entries when the launch's list had none; without IPv6 it is not. It then runs nICEr's own function on that list, whole, so Mozilla's filter judges the true address (a link-local address is dropped as it
  would be; the call the guard makes itself returns 0 in every case, by a sign limited to the thread and to that call). The placeholder becomes the address of the exit the road of this PeerConnection's context carries (`IPv6AddressOfTheExit`), flag
  TEMPORARY kept, whether the exit carries UDP or not, from the first gather on: there is nothing to wait for. It is dropped, and the connection gathers on IPv4 alone, when the context of the
  connection has no IPv6 (`StealthContextHasIPv6`, network/ipv6-literal), or when its road carries no address (the family is the launch's and the entry `*` has none: an address is never invented;
  the log says so at the level a diagnosis log keeps). The cells `direct-cli46u` and `e1e-permission-no-udp` of the wrapper's matrix (tests/_dualstack_matrix.py) measure the exit that carries
  no UDP against retail.
- IPv6 is one fact per context, read where retail receives the answer from the OS. The fact of the launch is the declaration's `v6` (`StealthLaunchExitHasIPv6`, from the parser's own answer
  `nr_stealth_declared_has_ipv6`, quiet, never a second reading); a context with a proxy of its own has the fact of the exit of that proxy, which Juggler publishes as the `v6` token of the entry of its id in
  `network.trr.stealth.roads` (network/doh). The connect of a TCP socket, the UDP socket of HTTP/3 and the family of a DNS lookup read it (network/ipv6-literal, network/doh); no
  pref `network.dns.disableIPv6` is written by anything: a page is never loaded over IPv6 while ICE says there is none, and Happy Eyeballs, which takes IPv6 addresses from the `ipv6hint` of an HTTPS record, finds the
  refusal at the connect, as on a Windows PC with no IPv6 route.
- R2, the default route. The default address of a family is the declared entry of that family of the list the gathering holds after the guard of the exit and Mozilla's filter (the address of the exit stands in the IPv6 entry); there is no route probe (no socket
  connected to the page's server or to a public address, no getsockname): Mozilla's `nr_ice_get_default_address` stays in the file and
  never runs, because the first statement of `nr_ice_get_default_local_address` is the guard `nr_stealth_default_local_address_guard`
  (nr_stealth_addrs.h; it always answers). A family the declaration does not have has no default
  address. A declared machine without a family asks for the family it has (`nr_stealth_default_family`): a page reached over IPv6 on
  a machine declared without IPv6 gets the IPv4 default address (the family of the page's server is a property of the real network
  path, which the declared machine hides: with no default address of the target's
  family the gathering finds no address at all). That choice is made in the guard and only when the context has a target for the lookup
  (`nr_ice_set_target_for_default_local_address_lookup`; the call of `nr_ice_set_local_addresses` that has one passes the target's family,
  as Mozilla writes it): the two calls without a target ask for IPv4 and for IPv6 as they are, so a request for IPv6 on a machine without
  IPv6 has no answer, never the IPv4 address. When there is no address at all the gathering fails as upstream does.
- R3, the sockets. A host UDP socket binds the wildcard of its family on a port of its connection and reports the declared address
  with that port. The ports are consecutive in the order the sockets are made, from a base drawn at random in 49152-65535 for each
  connection, as Windows hands them out; a port another socket holds, or one the system keeps (Windows reserves ranges of the dynamic
  range and answers "access denied"), is skipped, and the search goes through the whole range (`StealthHostPorts::NextAvailable`). The
  connection's counter is a member of `NrIceCtx` (`host_ports_`, drawn at random by the default constructor of `StealthHostPorts`, when the
  context is constructed). `nr_socket_local_create` is ours (nr_stealth_network.cpp): the nICEr socket factory of every context calls it
  (`ctx_socket_factory_vtbl`); for a host UDP socket of a declared address (a connection, UDP, neither wildcard nor loopback) it copies the
  address with the next port of the connection and runs Mozilla's function, renamed `nr_socket_local_create_Mozilla`, whole on it, once per
  try, until the answer is not R_ALREADY (16384 busy ports are R_ALREADY, a copy that fails is R_INTERNAL); every other call goes straight to
  Mozilla's body with the address it was given. The socket is ours, `StealthNrSocket` (nr_stealth_socket.{h,cpp}), derived from Mozilla's `NrSocket`: its `create` gives Mozilla's `create` the
  wildcard of a declared address and then writes the declared address with the bound port; its `sendto` and `recvfrom` call Mozilla's around the
  rewrite; its `close` releases the port. The port is registered as the last step of `StealthNrSocket::create`, so a create that aborts
  leaves nothing in the set. A datagram between two sockets of this process goes on the
  kernel's loopback while each end sees the other's declared address (`StealthOwnPorts`). "Of this process" is a port registered now, or one
  this socket has already exchanged a datagram with as ours (`StealthNrSocket::mExchangedWith`, which lives as long as the socket), in both
  directions: the close_notify of a closing PeerConnection is read after its socket released the port, and a datagram is still sent to a peer
  that just closed. A server on localhost the socket never exchanged with as ours keeps its address.
- mDNS. The parent's responder joins on the loopback and sends through it (`nr_stealth_mdns_interfaces`: the list is the
  declaration, whose address the OS does not own, so a join on it fails and the responder would never hear its own query; stealth_interface.rs
  sets, as the list goes into Mozilla's join loop, the multicast interface to the first address it joins on: a query would otherwise leave on the default multicast route and never come
  back to its socket, and on Linux a join on 127.0.0.1 hears nothing without it, captures/mdns-loopback/loopback-join of
  invisible_WebRTC). On the loopback it speaks in a group of its own, 239.255.0.251 (see the hooks below), so the query and the answer for
  our own .local names make the same round trip as on a real adapter; the names answer with the declared address.
- The mtransport unit tests gather on a declared adapter: `MtransportTest::SetUp` calls `StealthDeclareTestNetwork()` after `NR_reg_init()`, which sets
  STEALTHFOX_WEBRTC_NETWORK to a one-adapter declaration (`v4=192.168.10.20;v6=0`) when the environment has none. The variable is read when the interfaces are
  enumerated.

## Hooks in Mozilla files

Each is one line with the marker; the forms are those of STRUCTURE.md.

- `third_party/nICEr/src/stun/addrs.cpp`: our include in a block of ours after util.h (registration), and
  `_status = nr_stealth_declared_addrs(addrs, maxaddrs, count);` where Mozilla calls `stun_getaddrs_filtered` (call wrap, G29:
  the called name changes, the arguments are Mozilla's). The include block of the OS enumerators is Mozilla's, as in the tag.
- `third_party/nICEr/src/ice/ice_ctx.cpp`: our include (registration) and two guards, each the statement that follows the declarations of its function (this is C): in
  `nr_ice_get_default_local_address`
  `if (int rv; nr_stealth_default_local_address_guard(ctx, ip_version, addrs, addr_ct, addrp, &rv)) return rv;` (the route probe and the comparison loop below it never run), and in
  `nr_ice_set_local_addresses` `if (int rv; nr_stealth_exit_addrs_guard(ctx, stun_addrs, stun_addr_ct, &rv)) return rv;` (an anchor after `int default_addr_ct = 0;`: it returns before Mozilla's check of the list and
  before its filter, so the filter judges the address of the exit, and Mozilla's body runs once, on the list the guard made). Both take their result through their own out-parameter and never a Mozilla local.
- `third_party/nICEr/src/stun/addrs-{bsd,netlink,netlink-wireless,win32}.{cpp,h}`, `nicer.gyp`, `moz.yaml`: as in the tag (not in
  this folder's patch). The bsd files are listed in nicer.gyp for every OS and are compiled on every leg as an empty unit (their body is
  under `#if defined(BSD) || defined(DARWIN)`, and nicer.gyp defines `BSD` and `DARWIN` only under its BSD and Mac conditions, `LINUX` and `WIN32` under theirs): the case
  of G25 does not arise, no function of ours served them alone.
- `nricectx.cpp`: the signature of Mozilla's `nr_socket_local_create` is renamed `nr_socket_local_create_Mozilla` (function wrap, G1,
  one line; the continuation line of the signature keeps its alignment). `nricectx.h`: our include in a block of ours, the accessor
  `StealthPorts()` after `GetProxyConfig`, the member `host_ports_` after `proxy_config_` (construction is the default constructor of
  `StealthHostPorts`, so `NrIceCtx::NrIceCtx` and its includes are Mozilla's).
- `test/gtest_utils.h`: our include and the notice `StealthDeclareTestNetwork();` right after `NR_reg_init();` in `MtransportTest::SetUp` (where the base has it).
- Build lists: `dom/media/webrtc/transport/{moz.build,common.build,build/moz.build}`: one registration line each, after the closing
  bracket (`EXPORTS.transport += ["../nr_stealth_network.h"]` in build/moz.build, `TEST_DIRS += [...]`, and in common.build the one line
  `include("/dom/media/webrtc/transport/stealth.build")`, which lists our sources (`nr_stealth_network.cpp`, `StealthExitReflex.cpp`) and their include paths, so
  the PeerConnection build and the gtest build see the same list). The `common.build` line of network/doh is next to ours.
- The mDNS responder on the loopback. `ipc/StunAddrsRequestParent.cpp`: our include (registration); Mozilla's block that builds the list
  of the IPv4 addresses of the adapters is Mozilla's, and two one-line wraps decide what it feeds: the condition of
  `SendStunAddrs` is `if (StealthMdnsResponderWanted(!addrstring.empty()))` (true: the responder starts whatever list Mozilla built;
  Mozilla's operand is the argument) and the member of the wrapper object is `mAddrsString(StealthMdnsInterfaces(aAddrsString))`
  (`nr_stealth_mdns_interfaces()`, the loopback, in place of Mozilla's list). `mdns_service/src/lib.rs`: the join loop is Mozilla's, on the
  list that `stealth_interface::stealth_speak_through_first(&socket, addrs)` hands back untouched after setting the socket's multicast
  interface to the first of it and joining the group of our own on the loopback (a wrap of the loop's expression), plus the registrations `mod stealth_interface;` and
  `#[cfg(test)] mod stealth_tests;` after `extern crate log;`. Why: the responder joins on the loopback and speaks through
  it, not on the adapters of the list: the list is the declaration, whose address the OS does not own (a join on it fails, and the
  responder would never hear its own query); on the loopback the query and the answer make the same round trip through the responder's
  thread as on a real adapter. The responder speaks through the interface it joins on, or a query would leave on the default multicast
  route and never come back to its socket: on Linux a join on 127.0.0.1 hears nothing without it.
  Tests: the cargo tests of stealth_tests.rs and the gtest `TheResponderOnTheLoopbackAnswersAQueryForANameItRegistered` (they go
  through `MDNSService::start`); the gtest `TheResponderStartsOnTheLoopbackWhateverListMozillaBuilt` calls the two functions of
  `StunAddrsRequestParent.cpp` directly, and the test that goes through those two hooks is the wrapper's e2e above.
- `dom/media/webrtc/transport/nr_socket_prsock.cpp`: our include `nr_stealth_socket.h` (registration). R3 has no other line in the file: the two
  `new NrSocket()` of `NrSocketBase::CreateSocket` make a `StealthNrSocket(config)` instead, one line each, and both lines are hooks of
  network/proxy-udp (they also hand the socket its proxy config). `create`, `sendto`, `recvfrom` and `close` are Mozilla's, as in the tag but for the
  hooks of network/proxy-udp.
- `mdns_service/src/lib.rs`: where the responder's thread sets the group it sends to, Mozilla's address of the mDNS group is one wrap,
  `stealth_interface::stealth_group_of(&socket, ..)`: on the loopback the responder speaks in a group of its own, 239.255.0.251, never in
  224.0.0.251, because Windows keeps the interface of a send in the route of its group after the process is gone, and every other program that
  picks no interface would then send through the loopback. Three tests of Mozilla's in the same crate (`simple_query`, `rate_limited_query`,
  `repeat_failed_query`) listen in the mDNS group with the responder on the loopback: with this folder they do not apply.

## Our own files

- `dom/media/webrtc/transport/mdns_service/src/stealth_tests.rs`: the cargo tests of the responder and of its interface and group; lib.rs declares it with one line, `#[cfg(test)] mod stealth_tests;  // STEALTH-HOOK(...)`, after `extern crate log;`.
- `dom/media/webrtc/transport/mdns_service/src/stealth_interface.rs`: the multicast interface of the responder's socket, set as the list goes into the join loop, and the group it speaks in on the loopback; lib.rs declares it with `mod stealth_interface;  // STEALTH-HOOK(...)`.

- `dom/media/webrtc/transport/nr_stealth_socket.{h,cpp}`: the socket of a PeerConnection, `StealthNrSocket` (R3).
- `dom/media/webrtc/transport/nr_stealth_network.{h,cpp}` (the declaration, its parser, the interface list with the IPv6 placeholder, the default address and its guard, the host ports
  and `nr_socket_local_create`, the own-port rewrite, the default family and the two wraps of the mDNS responder),
  `dom/media/webrtc/transport/StealthExitReflex.cpp` (the guard of `nr_ice_set_local_addresses`, which puts the IPv6 address of the exit in the list),
  `dom/media/webrtc/transport/stealth.build` (the list of those sources, included by common.build),
  `dom/media/webrtc/transport/nr_stealth_nicer_config.h` (the USE_* definitions of the target `nicer` of `nicer.gyp`, included first by every unit of ours that includes a header of nICEr,
  so the unit sees nICEr's structures as the library is built; prebuild check 15 of the series is red when a unit misses it or when `nicer.gyp` changes its USE_*),
  `dom/media/webrtc/transport/third_party/nICEr/src/stun/nr_stealth_addrs.h` (the C prototypes nICEr's own sources call, with
  nothing but struct names: no path out of nICEr's include directories, so `nicer.gyp` is Mozilla's),
  `dom/media/webrtc/transport/test/nr_stealth_test_network.h`,
  `dom/media/webrtc/transport/test/gtest/{moz.build,TestStealthDeclaredNetwork.cpp,TestStealthDeclaredNetworkBirth.cpp,TestStealthExitReflex.cpp}`,
  `juggler/tests/ipv6_is_one_fact_of_the_declared_network.test.mjs`,
  `juggler/tests/the_host_network_is_read_nowhere_and_ports_are_the_connections.test.mjs`.
- `third_party/libwebrtc/api/location.h`: a header shim of the libwebrtc overrides, unrelated to the declaration (no other
  folder owns it).

## Shape

chosen: hooks=23 files=12 removed=6 conflicts=0; hooks inside the methods of NrSocket: hooks=31 files=13 removed=6 conflicts=0; why the socket is a class of ours and Mozilla's methods carry none of R3.

The anchor is the class `NrSocket` and its four virtual methods `create`, `sendto`, `recvfrom` and `close`: a next version that moves lines
inside them does not touch this folder, and one that changes a signature stops the build at the `override`. The two places where the class
is created are hooks of network/proxy-udp, one line each. No Mozilla code is copied. A taken port is still read from the NSPR error that
Mozilla's bind leaves, turned into `R_ALREADY` after the call. The hook that existed only for a test is gone; its seam lives in our class.
