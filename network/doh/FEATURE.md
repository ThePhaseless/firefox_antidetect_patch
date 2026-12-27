# network/doh

Category: build, other
Prefs: network.trr.stealth.roads (declared by platform/prefs, written by juggler/TrrPrefs.js, read by `StealthDeclaredRoads`,
netwerk/base/StealthRoute.cpp, in the socket process too). The other network.trr.* are Firefox's own; the build keeps
network.trr.async_connInfo off and network.trr.exclude-etc-hosts false.
Test: per theme below; HOOKS.json names the test of each hook. Gtests are in netwerk/test/gtest and
dom/media/webrtc/transport/test/gtest, e2e tests are the wrapper's (`tests/`), node tests are in juggler/tests.

## What it does

Behind a proxy, names are resolved by Firefox's own DNS-over-HTTPS (TRR), and the DoH request leaves by the proxy of the browser
context whose lookup caused it. The resolver is Mozilla's; there is no DNS gate of ours.

### 1. The context of a lookup

- `StealthTRRContext` (netwerk/ipc) takes the user context id from the origin suffix of the lookup and gives it to the load info
  of the TRR channel and to the stand-in channel of the proxy lookup, so the proxy filters answer for that context. The default
  context carries nothing. The cached connection info of the default server is not used for another context.
- The context reaches `ProxyConfigLookup::Create` as state of ours, set on the statement before the call and taken by the first
  statement of `Create`. In the socket process it travels in the message `StealthProxyLookupOrigin` of PSocketProcess, sent right
  before the constructor of PProxyConfigLookup and taken by the first statement of its receiver.
- Every lookup that enters the resolver (`ResolveHost`, `DetachCallback`) takes its TRR mode bits from the proxy of its context
  (`StealthFlagsFollowSession`), so no lookup asks the system resolver behind a proxy. The DoH request's own lookup of its server
  keeps its mode. Flags other than the two mode bits, and the address family, stay as the caller gave them.
- A channel of the session reads the mode TRR-only inside the scope its hook opens, and a DoH request takes the timeout of that mode.
- The connection to the DoH server is opened when the road of a context is born (`StealthTRRWarm`), and the road is confirmed
  once, as Mozilla confirms its DoH in mode 2: one NS query for `network.trr.confirmationNS` in the same tunnel. A DoH that does
  not answer is written in the road as the token `doh-none`.

Tests: `TestStealthTRRContext.*`, `TestStealthSessionResolver.*`, `TestStealthRequestTRRMode.*`, `StealthTRRWarm.*`; e2e
`test_context_proxy_only_resolves_by_doh_e2e.py`, `test_a_new_context_behind_a_proxy_finds_its_doh_connection_open_e2e.py`,
`test_a_page_opens_behind_a_proxy_when_the_doh_does_not_answer_e2e.py`; node
`doh_request_carries_the_context_of_its_lookup`, `the_context_list_matches_the_registry`,
`the_resolver_chooses_by_context`, `no_lookup_asks_for_the_system_resolver`.

### 2. The tunnel goes to the address the browser resolved

- Behind an HTTP or HTTPS proxy the CONNECT (HTTP/1.1 and HTTP/2) names the address the DoH of the session gave, not the name. The
  address is held in the connection info (`StealthConnectLiteral`), outside its hash key and the IPC, and kept by its clones.
  Transactions and speculative connections that meet a connection info before the lookup ends wait on one list and are resumed in
  the order they came. The IPv6 literal is bracketed by Mozilla's own function.
- A connection opened for a transaction that waited for the lookup of its origin, or made ahead for a speculative connection that
  waited, has the end of that lookup as its connectStart (`StealthConnectDnsPhase`, StealthConnectTarget.cpp): the moment it was
  decided, where Happy Eyeballs takes it at a user at home (HappyEyeballsConnectionAttempt.cpp:591-592). Every other connection
  keeps the start of its socket.
- The lookups ask for the families the prefetch of the channel asks for, so they join its records. The address is the first of a
  family the exit has; there is no retry on another.
- The host and port of an HTTPS record are followed; SNI, certificate check and the Host of the request stay the origin's.
- A road that sends the name, and a road with `doh-none` that takes names, hold nothing: the proxy is given the name, as the
  retail browser does. A road that sends the address never falls back to the name.
- A plain-text request is a CONNECT to port 80 only where the road accepts it (`ALWAYS_TUNNEL_VIA_PROXY`, set by Juggler);
  otherwise Mozilla's absolute form goes to the proxy.
- `DISABLE_RFC1918` judges the site, never the proxy, as it does for a user at the exit of the proxy.
- The HTTP/3 tunnel is not hooked: only a `masque` proxy opens one and a session never has one.

Tests: `StealthConnectTarget.*`, `StealthRoute.*`; e2e
`test_dualstack_matrix_e2e.py::test_every_cell_reads_what_retail_reads_or_its_difference_is_declared`,
`test_a_page_loads_behind_a_proxy_that_takes_the_name_when_the_lookup_of_the_name_gets_no_answer_e2e.py`,
`test_the_doh_questions_of_a_visit_behind_a_proxy_are_the_ones_retail_asks_direct_per_host_and_type_e2e.py`,
`test_a_new_name_costs_dns_time_behind_a_proxy_e2e.py`; node
`the_connect_of_a_proxied_tunnel_names_the_address_the_browser_resolved`, `proxy_info_leaves_name_resolution_to_the_browser`,
`an_http_proxy_tunnels_plain_http_only_where_the_road_accepts_port_80`.

### 3. Preconnect and the timings of a request

- A page's speculative connection whose proxy lookup answers with a proxy is started through that proxy, with the connection
  info the request will have (`StealthSpeculativeThroughProxy`). Through an HTTP or HTTPS proxy its transaction is a
  `StealthTunnelSpeculation`, which drives the CONNECT and the handshake ahead of the request. A proxy with credentials gets no
  such driver (a retail Firefox never sends that CONNECT), except for the DoH server.
- The CONNECT to the DoH server carries the Proxy-Authorization of its proxy info whatever transaction writes it
  (`StealthDohConnectAuthorization`); the request inside the tunnel never holds it.
- Behind a tunnel of the session, `connectStart`, `secureConnectionStart`, `connectEnd` and `requestStart` are those of a user
  with no proxy: three hooks hold `SENDING_TO` and the start of the handshake until the tunnel is up and note its 200.
- Inside a tunnel of the session the channel and the preconnect ask for the HTTPS record where the retail does without a proxy.
  With Happy Eyeballs on, the check of the CNAME is left out, as a request with Happy Eyeballs reads none.

Tests: `StealthTunnelSpeculation.*`, `StealthConnectTarget.*`; xpcshell `test_stealth_tunnel_timings.js`,
`test_stealth_speculative_connect_dns_strategy.js`; the dualstack matrix case `preconnect-http-proxy`.

### 4. Fail closed, one retry, a removed container

- A DoH request whose proxy lookup fails or cannot start ends with an error instead of failing over to DIRECT, in
  `TRRServiceChannel` and in the `nsHttpChannel` used on the main thread. The same holds for every channel of a context that has a
  proxy (`StealthProxyIsMandatory`). A context with no proxy keeps Mozilla's behaviour.
- A failed DoH lookup of the session is sent once more on a new connection when the failure is a connection failure
  (`StealthSessionRetryTRR`, first statement of `MaybeRetryTRRLookup`, calls Mozilla's `DoRetryTRR`). Timeouts, HTTP errors,
  answers of the server, cancellations and second attempts are not retried. After an authentication error of the proxy the
  retry is that of `StealthSessionRetriesAfterProxyAuth`, asked first by the hook.
- The tunnel of a DoH request carries the origin attributes of its context, so it is never shared with a context that has other
  credentials.
- When a context is removed (`contextual-identity-deleted`), the lookups of that container with a DoH request out are cancelled,
  its connection entries end on the socket thread, and no new DoH request, proxy answer or retry of it goes on.

Tests: `TestStealthSessionClosed.*`, `TestStealthSessionResolver.*`; e2e
`test_a_refused_first_doh_connect_is_retried_e2e.py`, `test_nothing_of_a_context_leaves_but_through_its_proxy_e2e.py`; node
`doh_never_goes_direct_when_its_proxy_is_lost`, `doh_request_on_the_main_thread_fails_closed`, `a_doh_request_answered_direct_is_ended`,
`a_channel_of_a_proxied_context_is_ended_when_its_proxy_lookup_fails`, `doh_tunnel_is_not_shared_between_credentials`,
`http_proxy_credentials_are_sent_preemptively_for_doh`.

### 5. The family of the exit and Happy Eyeballs

- A lookup asks for the families Mozilla gives it. Whether the exit of a context has IPv6 (`StealthContextHasIPv6`,
  network/ipv6-literal) orders the record a lookup of the session finishes with (IPv4 first on an exit without IPv6), chooses the
  address of a CONNECT and refuses an IPv6 peer of HTTP/3.
- Behind a SOCKS5 proxy that is sent the address a request has Happy Eyeballs, as a user at the exit has
  (`HappyEyeballsThroughTheSessionProxy`), and it prefers IPv4 where the exit has no IPv6. Every other proxy keeps Mozilla's value.
- There the delay between two connection attempts is Mozilla's pref plus the cost of the tunnel of that proxy (`StealthTunnelCost.h`):
  the timer runs from the start of the attempt, so without it a second attempt goes out where the retail browser at the exit makes one.
  The cost is the largest of the last eight connect durations of the proxy (host, port, user), the DoH one first
  and then every Happy Eyeballs attempt that connects, each from its own start; none yet is 0, and at most 256 proxies are remembered. It is the one delay of all attempts, QUIC followed by TCP included.

Tests: `StealthDeclaredNetwork.*`, `StealthConnectTarget.*`; e2e the dualstack matrix, `test_http3_through_the_proxy_e2e.py`,
`test_nothing_of_a_context_leaves_but_through_its_proxy_e2e.py` (case `fetch-name-socks5-he`); node
`happy_eyeballs_through_the_session_proxy_is_one_decision`, `ipv6_literal_fails_like_a_host_with_no_ipv6_route`.

### 6. Everything else a context asks by the network

- ICE: the name of a `stun:` or `turn:` server is resolved in the context of its PeerConnection, by `NrIceResolver` and, for TURN
  over TCP, by the socket transport of `WebrtcTCPSocket`.
- The OCSP request of a certificate and the TLS over a tunnel keep the context of the page.
- Safe Browsing completions of a page load are requested in the context of that page.
- Parental controls are declared off where the OS is read (the Windows service returns before its first OS call). The hosts file
  is not excluded. The profile lock looks up no host name (`MOZ_PROXY_BYPASS_PROTECTION` for that directory only).
- The roads of the session are written by `juggler/TrrPrefs.js` from the proxies the engine received: tokens of the proxy kind,
  the forms it takes, the families of the exit and `udp`, per context. A malformed value counts as a proxy for every context.
- Channels asked before the first proxy command wait; a warning that explains a hang reaches stderr (`say()`).

Tests: `StealthIceResolverContext.*`; e2e `test_nothing_of_a_context_leaves_the_windows_and_the_ocsp_e2e.py`,
`test_the_hosts_file_of_the_host_is_never_read_e2e.py`; node
`the_ice_name_is_resolved_in_the_context_of_the_peer_connection`, `the_ocsp_request_keeps_the_context_of_the_page`,
`the_safebrowsing_completion_keeps_the_context_of_the_page`, `parental_controls_are_declared_off_where_the_os_is_read`,
`trr_connection_info_is_not_cached_in_this_build`, `the_profile_lock_looks_up_no_host_name`, `trr_follows_the_proxies_present` (the engine never writes or clears
`network.trr.exclude-etc-hosts`; the gtests `TestStealthRequestTRRMode.ANameOfTheHostsFile*` say when the file counts),
`no_channel_leaves_before_the_session_proxy_is_decided`, `warnings_reach_a_sink_that_is_not_gated`.

### 7. No ECH behind a proxy

- A connection that uses a proxy on a road the session declared takes no ECH configuration from the HTTPS record:
  `StealthConnectEchConfig`, the one writer of `nsHttpConnectionInfo::SetEchConfig`, gives it an empty one. The condition is the
  resolver's (`StealthContextHasProxy` on the context of the connection; a malformed registry counts as a proxy). With the engine off
  Mozilla's behaviour holds: a Firefox behind a SOCKS proxy that resolves names locally has the record and uses ECH. A proxy that reads the SNI and refuses the outer name of ECH
  answers the ClientHello in clear, and the page ends in `SSL_ERROR_RX_RECORD_TOO_LONG`.
- What a page or a site sees: behind a proxy of the session the ClientHello carries the true name and the factory GREASE ECH, as of a Firefox
  with no configuration for the site; a direct connection, a host bypassed by the proxy included, is unchanged.
- The connection decides, not the context (a host the proxy settings leave out is direct), and the record and the cache of the resolver keep the configuration, so a direct context
  of the same browser is not touched. A preference would be global and change the direct connections too: retail uses the
  HTTPS record without DoH as well.

Tests: e2e `test_a_proxied_connection_uses_no_ech_and_a_direct_one_keeps_it_e2e.py`; gtest
`StealthConnectTarget.AProxiedConnectionOnADeclaredRoadKeepsNoEchConfiguration` (the engine on and off).

## Hooks in Mozilla files

Each hook is one line with the marker; HOOKS.json lists them.

- `netwerk/dns/`: `TRR.cpp` (context of the channel, cached connection info), `TRRService.cpp`/`.h`, `nsHostResolver.cpp`
  (`Init` notice for removed containers, TRR mode in `ResolveHost` and `DetachCallback`, record order in `CompleteLookupLocked`,
  retry), `nsHostResolver.h` and `nsHostRecord.h` (friend accessors).
- `netwerk/protocol/http/`: `TRRServiceChannel.cpp` (warm, context, fail closed, connection attributes), `nsHttpChannel.cpp`
  (fail closed, Happy Eyeballs, HTTPS record), `nsHttpConnectionMgr.cpp`/`.h`, `nsHttpConnectionInfo.cpp`/`.h`,
  `nsHttpConnection.cpp`, `Http2StreamTunnel.cpp`, `DnsAndConnectSocket.cpp`, `TlsHandshaker.cpp`, `TLSTransportLayer.cpp`,
  `HTTPSRecordResolver.cpp`, `AlternateServices.cpp`, `HappyEyeballsConnectionAttempt.cpp`, `moz.build`.
- `netwerk/base/`: `nsIOService.cpp` (preconnect), `TRRLoadInfo.h` and `.cpp` (owned by automation/navigation; these lines are
  ours).
- `netwerk/ipc/`: the message and its receivers, `ProxyConfigLookup` and `ProxyConfigLookupChild`, `SocketProcessParent`.
- `dom/media/webrtc/`: `nriceresolver.{h,cpp}`, `MediaTransportHandler.cpp`, `WebrtcTCPSocket.cpp` (the last owned by
  network/proxy-udp).
- `security/manager/ssl/nsNSSCallbacks.cpp`; `toolkit/components/url-classifier/`; `toolkit/components/parentalcontrols/
  nsParentalControlsServiceWin.cpp`; `toolkit/profile/moz.build`; `modules/libpref/init/StaticPrefList.yaml`
  (`network.trr.exclude-etc-hosts`, file owned by fingerprint/webgpu/adapter-declaration).

Where Mozilla asks for no signature change, the context goes as state of ours; the HTTP/2 `:authority` hook only chooses the host
and Mozilla writes it.

## Mozilla code we copy

Declared with STEALTH-MIRROR and a row of tools/mirror-ledger.json: `interim-1xx-dropped`, `httpsrr-off-in-a-tunnel`,
`speculative-httpsrr-when-ech`, `speculative-connect-info`, `beginconnect-altsvc-conditions`, `speculative-connect-attributes`
(the last three in StealthConnectTarget.cpp) and `ice-proxy-config` (StealthIceResolverContext.cpp).

## Limits

- A proxy that takes only addresses, with a DoH that does not answer, fails the page: there is nothing else to send
  (`StealthRoute.TheTokenChangesNothingWhereTheRoadSendsTheAddressAndNothingForOtherDestinations`).
- Behind a SOCKS5 proxy a new connection has the session's own DoH lookup, which asks A and AAAA, where the retail browser
  leaves the name to the proxy, whose resolver is asked A alone. This difference is intended (decision E4):
  `test_dualstack_matrix_e2e.py`, cell `preconnect-socks5`, expects `preconnect.dns ours=A+AAAA retail=A` on Windows
  (`tests/gates/dualstack_known_differences.json`).
- A DoH that answers when the road is born and goes mute later is not seen, because only the confirmation writes the token.
  A lookup then waits for `network.trr.request_timeout_mode_trronly_ms`. A road that sends only the name goes on with the
  name after that wait; a SOCKS road that also takes addresses fails the page, where the retail browser behind the same
  proxy loads it at once. No test covers this, and it is open.

- Behind the SOCKS5 proxy the delay between two attempts counts the cost of the tunnel, so a silent IPv6 costs that much more before
  IPv4 is tried. The netem cells of the wrapper compare the connections a site counts with the retail browser at the exit.

## Our own files

`netwerk/ipc/StealthTRRContext.{h,cpp}`, `netwerk/dns/StealthSessionResolver.{h,cpp}`, `netwerk/dns/StealthTRRRequest.{h,cpp}`,
`netwerk/dns/StealthTRRWarm.{h,cpp}`, `netwerk/protocol/http/StealthConnectTarget.{h,cpp}`,
`netwerk/protocol/http/StealthTunnelSpeculation.{h,cpp}`, `netwerk/protocol/http/StealthTunnelCost.{h,cpp}`, `dom/media/webrtc/transport/StealthIceResolverContext.{h,cpp}`,
`toolkit/components/parentalcontrols/StealthParentalControls.h`, the gtests and xpcshell tests above, `juggler/EarlyProxyHold.js`.

## Shape

chosen: hooks=127 files=47 removed=27 conflicts=0; one IPC message shared with network/proxy-udp: hooks=116 files=41 removed=26 conflicts=0; why the two messages order two different lookups, and one message for both needs a proof of its own for the order between the processes.

The other shape would replace StealthProxyLookupLoadInfo and StealthProxyLookupOrigin with one StealthProxyLookupContext, dropping a line of PSocketProcess.ipdl, SocketProcessParent.h and .cpp, ProxyConfigLookupChild.cpp and ProxyConfigLookup::Create.
One parks the load info the lookup channel is made from (netwerk/ipc/StealthDocumentChannel.cpp), the other the context of the TRR request (netwerk/ipc/StealthTRRContext.cpp), and each is taken by its own reader.

ECH behind a proxy is dropped in the one setter of `nsHttpConnectionInfo` (`SetEchConfig`), a rewrite of Mozilla's line. Two forms that leave the line untouched were discarded: hooks beside the callers need two hooks in two files, and a hook on the socket acts after the connection info has already said it uses ECH.
