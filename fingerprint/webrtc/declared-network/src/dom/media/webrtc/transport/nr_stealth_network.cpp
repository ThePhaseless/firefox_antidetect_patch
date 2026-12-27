/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* STEALTH-HOOK(fingerprint/webrtc/declared-network): see nr_stealth_network.h. */

#include "nr_stealth_network.h"

#include <stdlib.h>
#include <string.h>

#include "mozilla/Atomics.h"
#include "mozilla/Logging.h"
#include "mozilla/RandomNum.h"
#include "nsError.h"
#include "prerror.h"
#include "prio.h"
#include "prnetdb.h"
#include "private/pprio.h"  // PROsfd, PR_FileDesc2NativeHandle (StealthMakePortExclusive)

// nICEr is C++: its headers are not wrapped in extern "C". The config header first: the definitions nICEr is built with.
// clang-format off
#include "nr_stealth_nicer_config.h"
#include <csi_platform.h>
#include "nr_api.h"
#include "transport_addr.h"
#include "local_addr.h"
#include "stun_util.h"
#include "nr_socket.h"
#include "nr_socket_local.h"
#include "ice_ctx.h"
#include "nr_stealth_addrs.h"
// clang-format on

#include "nricectx.h"

namespace {

constexpr int kMaxDeclared = 2;

/* What the declared adapter is called inside nICEr: a key for the interface prioritizer and for the neighbour lookup
 * of the other family (nr_ice_get_assoc_interface_address), never readable by a page. */
constexpr char kIfname[] = "declared0";

/* The IPv6 entry of an exit that has IPv6: the unspecified address, a placeholder for the address the exit gives the machine
 * (the road of the context carries it, StealthExitReflex.cpp). Nothing of it reaches a page: the context that gathers replaces it, or drops it. */
constexpr char kUnspecifiedV6[] = "::";

/* A wired gigabit adapter: with one adapter, type and speed change no order a page can read
 * (nrinterfaceprioritizer.cpp), so they are the same for everyone. */
constexpr int kIfType = NR_INTERFACE_TYPE_WIRED;
constexpr int kIfSpeedKbps = 1000000;

int Fill(const char* aIp, int aFlags, nr_local_addr* aOut) {
  memset(aOut, 0, sizeof(*aOut));
  if (nr_str_port_to_transport_addr(aIp, nullptr, 0, IPPROTO_UDP, &aOut->addr)) {
    return R_BAD_DATA;
  }
  (void)strlcpy(aOut->addr.ifname, kIfname, sizeof(aOut->addr.ifname));
  aOut->interface.type = kIfType;
  aOut->interface.estimated_speed = kIfSpeedKbps;
  aOut->flags = aFlags;
  return 0;
}

/* A private IPv4 address of a home or office LAN: 10/8, 172.16/12, 192.168/16, and not the network's own address nor
 * its broadcast. Public, CGNAT (100.64/10), loopback, link-local, multicast and 0.x addresses are refused. */
bool IsPlausiblePrivateV4(const nr_transport_addr& aAddr) {
  if (aAddr.ip_version != NR_IPV4) {
    return false;
  }
  const uint8_t* b = reinterpret_cast<const uint8_t*>(&aAddr.u.addr4.sin_addr.s_addr);
  bool rfc1918 = b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168);
  return rfc1918 && b[3] != 0 && b[3] != 255;
}

int Fail(bool aLog, const char* aDecl, const char* aWhy, int* aCount) {
  *aCount = 0;
  if (!aLog) {
    return R_NOT_FOUND;
  }
  r_log(NR_LOG_STUN, LOG_ERR,
        "Stealth: no declared network (%s): STEALTHFOX_WEBRTC_NETWORK %s; no interface, no host candidate", aWhy,
        aDecl ? "does not parse" : "is not set");
  return R_NOT_FOUND;
}

/* The value of field `aKey` of a "k=v;k=v;k=v" declaration into `aOut` (it may be empty); false unless the field is
 * there exactly once. */
bool Field(const char* aDecl, const char* aKey, char* aOut, size_t aLen) {
  size_t klen = strlen(aKey);
  int found = 0;
  for (const char* p = aDecl;;) {
    const char* end = strchr(p, ';');
    size_t flen = end ? static_cast<size_t>(end - p) : strlen(p);
    if (flen > klen && !strncmp(p, aKey, klen) && p[klen] == '=') {
      size_t vlen = flen - klen - 1;
      if (vlen >= aLen) return false;
      memcpy(aOut, p + klen + 1, vlen);
      aOut[vlen] = '\0';
      ++found;
    }
    if (!end) break;
    p = end + 1;
  }
  return found == 1;
}

}  // namespace

/* The one place the IPv6 placeholder is made: the list of the launch (ParseNetwork) and the list of a context (the guard of
 * StealthExitReflex.cpp) take it from here, so the two lists have one form. */
extern "C" int nr_stealth_ipv6_placeholder(nr_local_addr* aOut) {
  return Fill(kUnspecifiedV6, NR_ADDR_FLAG_TEMPORARY, aOut);
}

/* The one parser. `aLog`: the interface list reports a bad declaration; the IPv6 fact asks quietly. */
static int ParseNetwork(const char* aDecl, nr_local_addr* aAddrs, int aMaxAddrs, int* aCount, bool aLog) {
  *aCount = 0;
  if (!aDecl || !*aDecl) {
    return Fail(aLog, nullptr, "missing", aCount);
  }
  int fields = 1;
  for (const char* p = aDecl; *p; ++p) fields += *p == ';';
  char v4[64], v6[8];
  // Exactly two fields: a p6, a third field, or a missing one is malformed.
  if (fields != 2 || !Field(aDecl, "v4", v4, sizeof(v4)) || !Field(aDecl, "v6", v6, sizeof(v6)) ||
      (strcmp(v6, "0") && strcmp(v6, "1"))) {
    return Fail(aLog, aDecl, "malformed", aCount);
  }
  // "v4=none" declares an exit with no IPv4: no IPv4 entry. An exit with neither family is no network.
  bool hasV4 = strcmp(v4, "none") != 0;
  bool hasV6 = !strcmp(v6, "1");
  if (!hasV4 && !hasV6) {
    return Fail(aLog, aDecl, "no address family", aCount);
  }
  nr_local_addr entries[kMaxDeclared];
  int n = 0;
  if (hasV4) {
    if (Fill(v4, 0, &entries[0]) || !IsPlausiblePrivateV4(entries[0].addr)) {
      return Fail(aLog, aDecl, "not a private IPv4 address of a LAN", aCount);
    }
    n = 1;
  }
  if (hasV6) {
    // The address is not declared: the exit has it, and the context that gathers takes it from the exit (StealthExitReflex.cpp).
    if (nr_stealth_ipv6_placeholder(&entries[n])) {
      return Fail(aLog, aDecl, "IPv6 placeholder", aCount);
    }
    ++n;
  }
  if (aMaxAddrs < n) {
    return Fail(aLog, aDecl, "no room", aCount);
  }
  for (int i = 0; i < n; ++i) {
    if (nr_local_addr_copy(&aAddrs[i], &entries[i])) {
      return Fail(aLog, aDecl, "copy", aCount);
    }
  }
  *aCount = n;
  return 0;
}

extern "C" int nr_stealth_parse_network(const char* aDecl, nr_local_addr* aAddrs, int aMaxAddrs, int* aCount) {
  return ParseNetwork(aDecl, aAddrs, aMaxAddrs, aCount, true);
}

extern "C" int nr_stealth_declared_has_ipv6(const char* aDecl, int* aHas) {
  nr_local_addr addrs[kMaxDeclared];
  int count = 0;
  *aHas = 0;
  if (ParseNetwork(aDecl, addrs, kMaxDeclared, &count, false)) {
    return R_NOT_FOUND;
  }
  *aHas = 0;
  for (int i = 0; i < count; ++i) {
    *aHas = *aHas || addrs[i].addr.ip_version == NR_IPV6;
  }
  return 0;
}

extern "C" int nr_stealth_declared_addrs(nr_local_addr* aAddrs, int aMaxAddrs, int* aCount) {
  return nr_stealth_parse_network(getenv("STEALTHFOX_WEBRTC_NETWORK"), aAddrs, aMaxAddrs, aCount);
}

extern "C" int nr_stealth_default_local_address(int aIpVersion, nr_local_addr* aAddrs, int aAddrCt,
                                                nr_local_addr* aOut) {
  for (int i = 0; i < aAddrCt; ++i) {
    if (aAddrs[i].addr.ip_version == aIpVersion) {
      return nr_local_addr_copy(aOut, &aAddrs[i]);
    }
  }
  return R_NOT_FOUND;
}

// The default address of a family is the declared one, and Mozilla's lookup of it (nr_ice_get_default_address, which connects a
// UDP socket toward the target of the lookup and reads its local address) never runs. That is not the same on every road as the
// retail. Behind a SOCKS proxy that resolves the names, the retail Firefox 159 on Windows takes as the target the peer the SOCKS
// layer reports, which is INADDR_ANY with remote DNS (netwerk/socket/nsSOCKSIOLayer.cpp:226-228, :1360-1368). The UDP connect
// fails with WSAEADDRNOTAVAIL (10049) for both families, so no default address is found, and nr_ice_set_local_addresses
// (ice_ctx.cpp, "failed to find default addresses") aborts with R_FAILED: without the permission of getUserMedia the retail
// gathers nothing there. Ours gathers on the declared default addresses, as the user at home does. That difference is
// measured against the retail by the check no_gathering_problems of the wrapper's tests/_dualstack_matrix.py (the retail
// references of the cells proxy-socks5-* that go through a SOCKS proxy that resolves the names), run by
// tests/test_dualstack_matrix_e2e.py::test_the_lab_is_built_and_retail_reads_what_the_lab_promises, and ours against the user at
// home by test_every_cell_reads_what_retail_reads_or_its_difference_is_declared of the same file.
extern "C" int nr_stealth_default_local_address_guard(nr_ice_ctx* aCtx, int aIpVersion, nr_local_addr* aAddrs,
                                                      int aAddrCt, nr_local_addr* aAddrp, int* aStatus) {
  // With a target for the lookup the family is the page's server's, which the declared machine may not have; without one
  // it is the family that was asked for.
  int family = aCtx->target_for_default_local_address_lookup
                   ? nr_stealth_default_family(aIpVersion, aAddrs, aAddrCt)
                   : aIpVersion;
  *aStatus = nr_stealth_default_local_address(family, aAddrs, aAddrCt, aAddrp);
  return 1;
}

extern "C" int nr_stealth_default_family(int aTargetIpVersion, nr_local_addr* aAddrs, int aAddrCt) {
  bool has4 = false, has6 = false;
  for (int i = 0; i < aAddrCt; ++i) {
    has4 = has4 || aAddrs[i].addr.ip_version == NR_IPV4;
    has6 = has6 || aAddrs[i].addr.ip_version == NR_IPV6;
  }
  if (aTargetIpVersion == NR_IPV6 && !has6 && has4) return NR_IPV4;
  if (aTargetIpVersion == NR_IPV4 && !has4 && has6) return NR_IPV6;
  return aTargetIpVersion;
}

extern "C" const char* nr_stealth_mdns_interfaces(void) { return "127.0.0.1;"; }

extern "C" int nr_stealth_addr_is_wildcard_ip(const nr_transport_addr* aAddr) {
  static const unsigned char kZero6[16] = {0};
  switch (aAddr->ip_version) {
    case NR_IPV4:
      return aAddr->u.addr4.sin_addr.s_addr == INADDR_ANY;
    case NR_IPV6:
      return !memcmp(aAddr->u.addr6.sin6_addr.s6_addr, kZero6, sizeof(kZero6));
    default:
      return 0;
  }
}

namespace {

/* `aAddr` with the address `aIp` and its own port and protocol. */
int WithAddress(const char* aIp, nr_transport_addr* aAddr) {
  uint16_t port;
  nr_transport_addr out;
  if (nr_transport_addr_get_port(aAddr, &port) ||
      nr_str_port_to_transport_addr(aIp, nullptr, port, aAddr->protocol, &out)) {
    return 0;
  }
  return !nr_transport_addr_copy(aAddr, &out);
}

bool IsOwnPeer(const nr_transport_addr* aSelf, const mozilla::StealthOwnPorts& aOwn,
               const nr_transport_addr* aAddr) {
  uint16_t port;
  return aSelf->ip_version == aAddr->ip_version && !nr_stealth_addr_is_wildcard_ip(aSelf) &&
         !nr_transport_addr_is_loopback(aSelf) && !nr_transport_addr_get_port(aAddr, &port) &&
         aOwn.Has(aAddr->ip_version, port);
}

}  // namespace

namespace {
mozilla::Atomic<bool> sFailNextSocketAttachForTests{false};
}  // namespace

void mozilla::StealthFailNextSocketAttachForTests(bool aFail) { sFailNextSocketAttachForTests = aFail; }

bool mozilla::StealthTakeFailNextSocketAttachForTests() { return sFailNextSocketAttachForTests.exchange(false); }

namespace {
mozilla::Atomic<int32_t> sFailNextBindForTests{0};
}  // namespace

void mozilla::StealthFailNextBindForTests(int32_t aError) { sFailNextBindForTests = aError; }

namespace {
#ifdef XP_WIN
/* A UDP socket bound to a port (not the kernel's choice, port 0) is the only one that can be bound to it, on any address: on
 * Windows a second socket bound to a specific address (127.0.0.1, the address of the LAN) on the port of a wildcard one is allowed
 * with no option, and the datagrams sent to that address go to IT, not to the wildcard socket (our own peers are reached at
 * 127.0.0.1:port, R3). SO_EXCLUSIVEADDRUSE, set before the bind, refuses that second bind, and makes our bind fail when any socket
 * already holds the port on any address: the caller takes the next port, as the kernel skips a busy one. The retail socket takes a
 * port the kernel chose and cannot be taken over either. Linux refuses the second bind already (no SO_REUSEADDR on this socket).
 * False when the option cannot be set: the socket is not bound without it. */
bool StealthMakePortExclusive(PRFileDesc* aFd, const PRNetAddr* aAddr) {
  const uint16_t port = aAddr->raw.family == PR_AF_INET6 ? aAddr->ipv6.port : aAddr->inet.port;
  PRFileDesc* native = PR_GetIdentitiesLayer(aFd, PR_NSPR_IO_LAYER);
  if (!port || !native || PR_GetDescType(native) != PR_DESC_SOCKET_UDP) {
    return true;
  }
  const PROsfd osfd = PR_FileDesc2NativeHandle(native);
  const int exclusive = 1;
  if (osfd == -1 || setsockopt(static_cast<SOCKET>(osfd), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                               reinterpret_cast<const char*>(&exclusive), sizeof(exclusive))) {
    PR_SetError(PR_UNKNOWN_ERROR, osfd == -1 ? 0 : WSAGetLastError());
    return false;
  }
  return true;
}
#else
bool StealthMakePortExclusive(PRFileDesc*, const PRNetAddr*) { return true; }
#endif
}  // namespace

bool mozilla::StealthBind(PRFileDesc* aFd, const PRNetAddr* aAddr) {
  if (const int32_t injected = sFailNextBindForTests.exchange(0)) {
    PR_SetError(injected, 0);
    return false;
  }
  return StealthMakePortExclusive(aFd, aAddr) && PR_Bind(aFd, aAddr) == PR_SUCCESS;
}

bool mozilla::StealthTcpBindAddress(const char* aDeclaredAddress, uint16_t aNicerPort, PRNetAddr* aOut) {
  static LazyLogModule sLog("WebrtcTCPSocket");
  PRNetAddr declared;
  if (!aDeclaredAddress || PR_SUCCESS != PR_StringToNetAddr(aDeclaredAddress, &declared) ||
      PR_SUCCESS != PR_SetNetAddr(PR_IpAddrAny, declared.raw.family, 0, aOut)) {
    MOZ_LOG(sLog, LogLevel::Error, ("StealthTcpBindAddress: %s is not an address", aDeclaredAddress ? aDeclaredAddress : "(null)"));
    return false;
  }
  MOZ_LOG(sLog, LogLevel::Debug, ("StealthTcpBindAddress: wildcard of the family of %s, port 0 (nICEr proposed %u)",
                                  aDeclaredAddress, static_cast<unsigned>(aNicerPort)));
  return true;
}

int nr_stealth_own_peer_to_kernel(const nr_transport_addr* aSelf, const mozilla::StealthOwnPorts& aOwn,
                                  nr_transport_addr* aAddr) {
  if (!IsOwnPeer(aSelf, aOwn, aAddr) ||
      nr_transport_addr_cmp(aSelf, aAddr, NR_TRANSPORT_ADDR_CMP_MODE_ADDR)) {
    return 0;
  }
  return WithAddress(aAddr->ip_version == NR_IPV4 ? "127.0.0.1" : "::1", aAddr);
}

int nr_stealth_own_peer_from_kernel(const nr_transport_addr* aSelf, const mozilla::StealthOwnPorts& aOwn,
                                    nr_transport_addr* aAddr) {
  if (!IsOwnPeer(aSelf, aOwn, aAddr) || !nr_transport_addr_is_loopback(aAddr)) {
    return 0;
  }
  char self[64];
  if (nr_transport_addr_get_addrstring(aSelf, self, sizeof(self))) {
    return 0;
  }
  return WithAddress(self, aAddr);
}

mozilla::StealthHostPorts::StealthHostPorts() : StealthHostPorts(RandomUint64OrDie()) {}

/* The wrapper of Mozilla's nr_socket_local_create (the body, nr_socket_local_create_Mozilla, is in nricectx.cpp): see
 * nr_stealth_network.h. A host UDP socket of a declared address takes the next port of its connection (R3); a busy one
 * is skipped (R_ALREADY from NrSocket::create), as the kernel skips it. */
int nr_socket_local_create(void* obj, nr_transport_addr* addr, nr_socket** sockp) {
  if (!obj || addr->protocol != IPPROTO_UDP || nr_stealth_addr_is_wildcard_ip(addr) ||
      nr_transport_addr_is_loopback(addr)) {
    return nr_socket_local_create_Mozilla(obj, addr, sockp);
  }
  nr_transport_addr chosen;
  int r = R_ALREADY;
  bool internalError = false;
  static_cast<mozilla::NrIceCtx*>(obj)->StealthPorts().NextAvailable([&](uint16_t aPort) {
    if (nr_transport_addr_copy(&chosen, addr) || nr_transport_addr_set_port(&chosen, aPort)) {
      internalError = true;
      return true;
    }
    r = nr_socket_local_create_Mozilla(obj, &chosen, sockp);
    return r != R_ALREADY;
  });
  return internalError ? R_INTERNAL : r;
}

mozilla::StealthOwnPorts& mozilla::StealthOwnPortsOfThisProcess() {
  static mozilla::StealthOwnPorts sOwn;
  return sOwn;
}

namespace mozilla {

bool StealthMdnsResponderWanted(bool aMozilla) {
  (void)aMozilla;
  return true;
}

std::string StealthMdnsInterfaces(const std::string& aMozilla) {
  (void)aMozilla;
  return nr_stealth_mdns_interfaces();
}

}  // namespace mozilla
