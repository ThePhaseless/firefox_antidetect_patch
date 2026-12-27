/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The multicast interface and group of the responder's socket (MDNSService::start).
//
// On the loopback the responder speaks through it (a query it sends would otherwise leave on the default multicast route and
// never come back to its own socket, which is how it answers a name it registered; on Linux a join on 127.0.0.1 hears nothing
// without IP_MULTICAST_IF) and in a group of its own, never in the mDNS one. With an interface of the network everything is
// Mozilla's: the list goes into its join loop as it came, with the first of it set on the socket.

use std::net::{Ipv4Addr, SocketAddr, UdpSocket};

// Windows keeps the interface of a send in the route of its group, after the process is gone: a send to 224.0.0.251 through the
// loopback leaves every other program that picks no interface sending there. Hence a group of ours (RFC 2365, local scope).
pub const STEALTH_LOOPBACK_GROUP: Ipv4Addr = Ipv4Addr::new(239, 255, 0, 251);

pub fn stealth_speak_through_first(socket: &UdpSocket, addrs: Vec<Ipv4Addr>) -> Vec<Ipv4Addr> {
    if let Some(addr) = addrs.first() {
        if let Err(err) = socket2::SockRef::from(socket).set_multicast_if_v4(addr) {
            warn!("Could not send multicast through interface: {:?}: {}", addr, err);
        }
        if addr.is_loopback() {
            if let Err(err) = socket.join_multicast_v4(&STEALTH_LOOPBACK_GROUP, addr) {
                warn!("Could not join multicast group on interface: {:?}: {}", addr, err);
            }
            return Vec::new();
        }
    }
    addrs
}

// Where the responder sends: its own group when the interface of its socket is the loopback, `group` otherwise.
pub fn stealth_group_of(socket: &UdpSocket, group: SocketAddr) -> SocketAddr {
    match socket2::SockRef::from(socket).multicast_if_v4() {
        Ok(interface) if interface.is_loopback() => {
            SocketAddr::from((STEALTH_LOOPBACK_GROUP, group.port()))
        }
        _ => group,
    }
}
