/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// When the exit of a context has no IPv6, a literal IPv6 destination fails the
// way connect() fails on a Windows machine with the IPv6 stack and no IPv6
// route, and so does the UDP socket of HTTP/3 to an IPv6 peer. The table is the
// predicate's: which NSPR error (0 = connect as usual) each address gets. The
// exit is a fact of the context (StealthExitHasIPv6ForTests), never a pref the DNS code
// shares. The suite is StealthDeclaredNetwork, which the candidate's gtest
// filter runs.
//
// A destination behind a SOCKS proxy is judged like a direct one: the exit of
// the context is the proxy's, and it has no IPv6 when the context says so. The
// connect fails the way the SOCKS layer of Mozilla reports a destination its
// proxy rejects (PR_UNKNOWN_ERROR, the real error in the OS error), and an
// HTTP/3 peer behind a SOCKS5 proxy is refused like a direct one.
//
// The road to the user's own proxy is not a destination: the address of an HTTP
// or HTTPS proxy is not judged, whatever the exit has.

#include "../../base/StealthExitFamily.h"
#include "../../base/StealthIPv6Literal.h"
#include "gtest/gtest.h"
#include "mozilla/net/DNS.h"
#include "nsString.h"
#include "prerr.h"
#include "prio.h"
#include "prnetdb.h"

using namespace mozilla::net;

namespace {

struct Row {
  const char* text;
  PRErrorCode ifDisabled;
};

// What connect() does on Windows for each class, IPv6 declared off:
//  - a global, unique-local or documentation address has no route:
//    WSAENETUNREACH, PR_NETWORK_UNREACHABLE_ERROR;
//  - the unspecified address and a multicast address are WSAEADDRNOTAVAIL,
//    PR_ADDRESS_NOT_AVAILABLE_ERROR;
//  - ::1 connects, and a link-local address is left to the OS (it needs an
//    interface; the answer is the OS's own).
const Row kRows[] = {
    {"2001:db8::1", PR_NETWORK_UNREACHABLE_ERROR},
    {"2606:4700:4700::1111", PR_NETWORK_UNREACHABLE_ERROR},
    {"2a00:1450:4002::68", PR_NETWORK_UNREACHABLE_ERROR},
    {"fc00::1", PR_NETWORK_UNREACHABLE_ERROR},
    {"fd12:3456:789a::1", PR_NETWORK_UNREACHABLE_ERROR},
    {"fec0::1", PR_NETWORK_UNREACHABLE_ERROR},
    {"64:ff9b::808:808", PR_NETWORK_UNREACHABLE_ERROR},
    {"::1", 0},
    {"fe80::1", 0},
    {"febf::1", 0},
    {"ff02::1", PR_ADDRESS_NOT_AVAILABLE_ERROR},
    {"ff05::1:3", PR_ADDRESS_NOT_AVAILABLE_ERROR},
    {"::", PR_ADDRESS_NOT_AVAILABLE_ERROR},
    // IPv4-mapped is no route question: StealthConnectError judges it (below).
    {"::ffff:192.0.2.4", 0},
    {"::ffff:127.0.0.1", 0},
    // Not in ::ffff:0:0/96 (the translated and the compatible forms): plain
    // IPv6 addresses, so the route rule applies to them.
    {"::ffff:0:192.0.2.4", PR_NETWORK_UNREACHABLE_ERROR},
    {"::192.0.2.4", PR_NETWORK_UNREACHABLE_ERROR},
    // IPv4 is not this predicate's.
    {"192.0.2.4", 0},
    {"127.0.0.1", 0},
    {"0.0.0.0", 0},
    {"192.168.1.1", 0},
};

// A direct connection to an IPv4-mapped literal (::ffff:0:0/96): on Windows a
// Firefox-style socket (IPV6_V6ONLY on) fails it with WSAEADDRNOTAVAIL,
// PR_ADDRESS_NOT_AVAILABLE_ERROR, whatever IPv6 is declared; on every OS now.
const char* const kMapped[] = {"::ffff:192.0.2.4", "::ffff:127.0.0.1",
                               "::ffff:0.0.0.0", "::ffff:192.168.1.1",
                               "::ffff:102:304"};

NetAddr Parse(const char* aText) {
  NetAddr addr;
  EXPECT_TRUE(NS_SUCCEEDED(addr.InitFromString(nsDependentCString(aText), 443)))
      << aText;
  return addr;
}

}  // namespace

TEST(StealthDeclaredNetwork, AnIPv6LiteralFailsLikeAHostWithNoIPv6Route)
{
  for (const Row& row : kRows) {
    EXPECT_EQ(StealthIPv6ConnectError(Parse(row.text), true), row.ifDisabled)
        << row.text;
  }
}

TEST(StealthDeclaredNetwork, NothingIsBlockedWhileIPv6IsDeclared)
{
  for (const Row& row : kRows) {
    EXPECT_EQ(StealthIPv6ConnectError(Parse(row.text), false), 0) << row.text;
  }
}

TEST(StealthDeclaredNetwork, AnAddressThatIsNotIPv6OrIPIsLeftAlone)
{
  NetAddr empty;
  EXPECT_EQ(StealthIPv6ConnectError(empty, true), 0);
  NetAddr local;
  local.raw.family = AF_LOCAL;
  EXPECT_EQ(StealthIPv6ConnectError(local, true), 0);
}

TEST(StealthDeclaredNetwork, TheConnectFailsWithTheRealErrorAndSendsNothing)
{
  // The exit of context 7 has no IPv6: it has a proxy of its own, and its entry
  // in the roads has no token v6.
  const bool exitHasIPv6 =
      StealthExitHasIPv6ForTests(7, "7=socks5,name,address,v4"_ns, true);
  ASSERT_FALSE(exitHasIPv6);
  NetAddr addr = Parse("2001:db8::1");
  PRNetAddr prAddr;
  NetAddrToPRNetAddr(&addr, &prAddr);
  PRFileDesc* fd = PR_OpenTCPSocket(PR_AF_INET6);
  ASSERT_TRUE(fd);
  PR_SetError(0, 0);
  // Refused before the system is asked: the socket is never connected, so no
  // SYN leaves for the documentation prefix.
  EXPECT_EQ(StealthConnect(fd, addr, StealthConnectTarget::kDirect,
                           exitHasIPv6, &prAddr, PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_NETWORK_UNREACHABLE_ERROR);
  PR_Close(fd);
}

// The negative control of the one above: the same addresses, for a context
// whose exit has IPv6, are not refused by us (the system is asked, as in
// retail). It would be red without the hook's fact being the context's: a
// refusal that ignored the exit would fail every row here.
TEST(StealthDeclaredNetwork, TheSameConnectIsNotRefusedWhileTheExitHasIPv6)
{
  for (const Row& row : kRows) {
    NetAddr addr = Parse(row.text);
    if (addr.raw.family != AF_INET6 || addr.IsIPAddrV4Mapped()) {
      continue;
    }
    const bool exitHasIPv6 =
        StealthExitHasIPv6ForTests(7, "7=socks5,name,address,v4,v6:2001:db8::1"_ns, false);
    ASSERT_TRUE(exitHasIPv6);
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect,
                                  !exitHasIPv6),
              0)
        << row.text;
  }
}

TEST(StealthDeclaredNetwork, AnIPv4MappedLiteralFailsLikeWindowsWhateverTheDeclaration)
{
  for (const char* text : kMapped) {
    NetAddr addr = Parse(text);
    ASSERT_EQ(addr.raw.family, AF_INET6) << text;
    // IPv6 declared off, and declared on: the same error.
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, true),
              PR_ADDRESS_NOT_AVAILABLE_ERROR)
        << text;
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, false),
              PR_ADDRESS_NOT_AVAILABLE_ERROR)
        << text;
  }
  // Outside ::ffff:0:0/96 the mapped rule does not apply: with IPv6 declared on
  // nothing is refused, with it off the route rule answers (unreachable, not
  // "not available").
  for (const char* text : {"::ffff:0:192.0.2.4", "::192.0.2.4"}) {
    NetAddr addr = Parse(text);
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, false),
              0)
        << text;
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, true),
              PR_NETWORK_UNREACHABLE_ERROR)
        << text;
  }
  // The route rule is unchanged for every other row, direct.
  for (const Row& row : kRows) {
    NetAddr addr = Parse(row.text);
    bool mapped = addr.raw.family == AF_INET6 && addr.IsIPAddrV4Mapped();
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, true),
              mapped ? PR_ADDRESS_NOT_AVAILABLE_ERROR : row.ifDisabled)
        << row.text;
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kDirect, false),
              mapped ? PR_ADDRESS_NOT_AVAILABLE_ERROR : 0)
        << row.text;
  }
}

TEST(StealthDeclaredNetwork, AnIPv4MappedAddressIsLeftAloneBehindASocksProxy)
{
  for (const char* text : kMapped) {
    NetAddr addr = Parse(text);
    // The destination of a SOCKS connection travels to the proxy.
    EXPECT_EQ(
        StealthConnectError(addr, StealthConnectTarget::kBehindSocksProxy, true),
        0)
        << text;
    EXPECT_EQ(StealthConnectError(addr, StealthConnectTarget::kBehindSocksProxy,
                                  false),
              0)
        << text;
  }
  // IPv4 is never judged.
  NetAddr v4 = Parse("192.0.2.4");
  EXPECT_EQ(StealthConnectError(v4, StealthConnectTarget::kDirect, true), 0);
  EXPECT_EQ(StealthConnectError(v4, StealthConnectTarget::kDirect, false), 0);
}

TEST(StealthDeclaredNetwork, ADirectConnectToAMappedLiteralFailsAndSendsNothing)
{
  // The exit has IPv6: the mapped literal is refused all the same.
  NetAddr addr = Parse("::ffff:127.0.0.1");
  PRNetAddr prAddr;
  NetAddrToPRNetAddr(&addr, &prAddr);
  PRFileDesc* fd = PR_OpenTCPSocket(PR_AF_INET6);
  ASSERT_TRUE(fd);
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(fd, addr, StealthConnectTarget::kDirect, true,
                           &prAddr, PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_ADDRESS_NOT_AVAILABLE_ERROR);
  PR_Close(fd);
}

// The UDP socket of HTTP/3. A direct socket to an IPv6 peer that has a route
// question (the rows that are PR_NETWORK_UNREACHABLE_ERROR above) is refused
// when the exit has no IPv6; the class the bind does not ask about (loopback,
// link-local, IPv4-mapped, multicast, the unspecified address) and IPv4 are
// not. The connection behind a SOCKS5 proxy and the one inside a tunnel are
// the tests below.
TEST(StealthDeclaredNetwork, AnHttp3PeerOnIPv6IsRefusedWhenTheExitHasNoIPv6)
{
  for (const Row& row : kRows) {
    NetAddr peer = Parse(row.text);
    const bool refused = row.ifDisabled == PR_NETWORK_UNREACHABLE_ERROR;
    // No IPv6 at the exit: refused for a routable IPv6 peer.
    EXPECT_EQ(StealthUdpPeerIsUnreachable(peer, false), refused) << row.text;
    // The negative control: the same peer, the exit has IPv6.
    EXPECT_FALSE(StealthUdpPeerIsUnreachable(peer, true)) << row.text;
  }
  // The classes that stay out, spelled: they are the ones the TCP rule
  // answers with something else than "no route".
  for (const char* text : {"::1", "fe80::1", "ff02::1", "::",
                           "::ffff:192.0.2.4", "192.0.2.4", "127.0.0.1"}) {
    EXPECT_FALSE(StealthUdpPeerIsUnreachable(Parse(text), false)) << text;
  }
  // A routable one is the case the pref could not catch.
  EXPECT_TRUE(
      StealthUdpPeerIsUnreachable(Parse("2606:4700:4700::1111"), false));
}

TEST(StealthDeclaredNetwork, AnIPv6DestinationBehindASocksProxyIsUnreachableWhenTheExitHasNoIPv6)
{
  // The exit of the context is the proxy's and it has no IPv6: the destination
  // the proxy would reach is judged as a direct one is, by the route rule.
  for (const Row& row : kRows) {
    NetAddr addr = Parse(row.text);
    // The IPv4-mapped rows are 0 in the table: that rule is the direct
    // connection's alone.
    EXPECT_EQ(StealthConnectError(
                  addr, StealthConnectTarget::kBehindSocksProxy, true),
              row.ifDisabled)
        << row.text;
    // The negative control: the exit has IPv6, nothing is refused.
    EXPECT_EQ(StealthConnectError(
                  addr, StealthConnectTarget::kBehindSocksProxy, false),
              0)
        << row.text;
  }
  NetAddr global = Parse("2606:4700:4700::1111");
  EXPECT_EQ(StealthConnectError(
                global, StealthConnectTarget::kBehindSocksProxy, true),
            PR_NETWORK_UNREACHABLE_ERROR);
}

TEST(StealthDeclaredNetwork, ARefusedDestinationBehindASocksProxyFailsAsWhenTheProxyRefusesIt)
{
  NetAddr addr = Parse("2606:4700:4700::1111");
  PRNetAddr prAddr;
  NetAddrToPRNetAddr(&addr, &prAddr);
  // A socket of the other family: were PR_Connect called, it would fail at once
  // with an address-family error, so the test needs no network and no wait, and
  // the error it leaves is not the one asserted.
  PRFileDesc* fd = PR_OpenTCPSocket(PR_AF_INET);
  ASSERT_TRUE(fd);

  // Behind a SOCKS proxy: the rejection of the proxy, PR_UNKNOWN_ERROR with the
  // real error in the OS error, which nsSocketTransport::InitiateSocket reads
  // as NS_ERROR_CONNECTION_REFUSED (no proxy failover).
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(fd, addr, StealthConnectTarget::kBehindSocksProxy,
                           false, &prAddr, PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_UNKNOWN_ERROR);
  EXPECT_EQ(PR_GetOSError(), PR_NETWORK_UNREACHABLE_ERROR);

  // The control: a direct connection keeps the error as the code of the call.
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(fd, addr, StealthConnectTarget::kDirect, false,
                           &prAddr, PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_NETWORK_UNREACHABLE_ERROR);
  EXPECT_EQ(PR_GetOSError(), 0);
  PR_Close(fd);
}

// A proxy the user reaches over IPv6, with an exit that has no IPv6: the
// connect goes to the system as Mozilla makes it. The exit's families say what
// the destinations can be, not how the proxy is reached.
TEST(StealthDeclaredNetwork, TheAddressOfAnHttpProxyIsNotJudged)
{
  NetAddr addr = Parse("2606:4700:4700::1111");
  PRNetAddr prAddr;
  NetAddrToPRNetAddr(&addr, &prAddr);
  // A socket of the other family, as above: the system's own answer to this
  // connect is an address-family error, at once and with nothing sent.
  PRFileDesc* bare = PR_OpenTCPSocket(PR_AF_INET);
  ASSERT_TRUE(bare);
  PR_SetError(0, 0);
  ASSERT_EQ(PR_Connect(bare, &prAddr, PR_INTERVAL_NO_WAIT), PR_FAILURE);
  const PRErrorCode system = PR_GetError();
  PR_Close(bare);
  ASSERT_NE(system, PR_NETWORK_UNREACHABLE_ERROR);

  PRFileDesc* fd = PR_OpenTCPSocket(PR_AF_INET);
  ASSERT_TRUE(fd);
  // An HTTP or HTTPS proxy: a proxy host, a transport that is not transparent.
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(addr, false, "proxy.example"_ns, false, fd, &prAddr,
                           PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), system);

  // The controls: the same address as a destination is judged, with no proxy
  // and behind a SOCKS proxy.
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(addr, false, ""_ns, false, fd, &prAddr,
                           PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_NETWORK_UNREACHABLE_ERROR);
  PR_SetError(0, 0);
  EXPECT_EQ(StealthConnect(addr, true, "proxy.example"_ns, false, fd, &prAddr,
                           PR_INTERVAL_NO_WAIT),
            PR_FAILURE);
  EXPECT_EQ(PR_GetError(), PR_UNKNOWN_ERROR);
  EXPECT_EQ(PR_GetOSError(), PR_NETWORK_UNREACHABLE_ERROR);
  PR_Close(fd);
}
