# network/route

Category: build
Prefs: network.trr.stealth.roads (read by `StealthRoadOf`; declared by platform/prefs, written by juggler/TrrPrefs.js: network/doh)
Test: StealthRoute.* (netwerk/test/gtest/TestStealthRoute.cpp). The rule: AFullRoadSendsTheAddress,
ANamesOnlyRoadSendsTheNameAfterOurLookup, TheDoHServerGoesByItsAddressOnlyWhereTheExitHasIPv4, TheFamiliesAreThoseOfTheExit,
WithoutAProxyTheSystemResolvesAsTheRetail, AnAddressDestinationGoesAsWritten, ASocksRoadThatAcceptsAddressesDoesNotWaitForOurLookup,
AProxyThatWasNotMeasuredGoesByName, AnUnmeasuredSocks4GoesByItsIPv4AddressAsTheRetail,
ANameOnARoadWhoseDoHDidNotAnswerIsHeldByNothingAndTheProxyIsStillToldTheName,
TheTokenChangesNothingWhereTheRoadSendsTheAddressAndNothingForOtherDestinations,
ARoadThatTakesBothFormsAndWhoseDoHDidNotAnswerHasTheNameAlone, ALiteralOnARoadWhoseDoHDidNotAnswerGoesAsOnARoadThatAnswered,
TheNameGoesToTheProxyWhereTheRoadSendsItAndNowhereElse. The text of the registry: the other StealthRoute tests of the file. Each
test carries its negative control: the same input with one fact of the road flipped gives the other outcome.

## What it does

One rule says how a destination is reached through a road: `StealthRouteFor` in `netwerk/base/StealthRoute.h`. A road is the record
the core measures for one proxy, or for the direct line: the forms of destination the proxy accepts in a tunnel (a name, an address,
the port 80), what the exit behind it has (IPv4; IPv6, as the address the core measured, the token `v6:<address>`; UDP whole or
none), and whether its DNS over HTTPS answered when the road was born (the token `doh-none` when it did not).

With no proxy the system resolves and nothing waits, as the retail does. With a proxy the session's own DNS over HTTPS resolves; the
proxy receives an address only when the road accepts addresses and the exit has that family, and the name otherwise, decided per road
and never per destination; a SOCKS4 proxy never receives a name (the retail resolves and sends the IPv4 address) and no IPv6 address;
a road on which no form was measured is valid and takes what the retail sends to that kind of proxy; the DoH server is a destination
like the others, with one IPv4 bootstrap address. A connection to a name waits for our lookup only through an HTTP proxy, or where the
proxy receives the name; on a road whose DoH did not answer and that sends the name, nothing waits and the browser does not resolve
the origin, as the retail behind that proxy does not.

The route says nothing about datagrams or about plain http:// requests in a tunnel: the proxy info of the session carries both
(`udpFlagFor` and `tunnelFlagFor`, juggler/SessionRoute.js).

`StealthRoadFrom` reads the road of a context from the text of the registry of the roads, strictly: one malformed entry gives no road
to any context; `StealthRoadOf` reads the registry from the pref. `StealthRouteOfConnection`
(`netwerk/protocol/http/StealthConnectTarget.cpp`, network/doh) applies the rule to the road of the user context of a connection, and
`StealthNameGoesToTheProxy` to the entry of one record.

## Hooks in Mozilla files

- `netwerk/base/moz.build` (`UNIFIED_SOURCES`): registers StealthRoute.cpp. The directory's build list is where a source file is
  added. Without it the engine does not link.

## Our own files

- `netwerk/base/StealthRoute.cpp`, `netwerk/base/StealthRoute.h`
- `netwerk/test/gtest/TestStealthRoute.cpp`, `netwerk/test/gtest/TestStealthRouteOfAConnection.cpp`
- `juggler/tests/the_model_of_the_engines_rule_answers_as_the_table_of_its_gtest.test.mjs`: the model Juggler's tests use answers as
  the table of the gtest.

## Shape

chosen: hooks=1 files=1 removed=0 conflicts=0; the body of StealthRoute.cpp inline in StealthRoute.h: hooks=0 files=0 removed=0 conflicts=0; why a long source file would move into a header that several files include.

The other shape would drop the line of netwerk/base/moz.build that compiles StealthRoute.cpp.
StealthRoute.h is included by sources in netwerk/base, netwerk/dns, netwerk/protocol/http, juggler/exitreflex and the gtests, and each would compile the whole body.
