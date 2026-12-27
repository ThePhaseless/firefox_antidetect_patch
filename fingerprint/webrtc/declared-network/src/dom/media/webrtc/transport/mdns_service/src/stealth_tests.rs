/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(fingerprint/webrtc/declared-network)
//
// The responder started on the loopback, as the parent starts it (the declared address is not the host's, so the loopback is the
// interface given): its join of our group and the multicast interface it sets on its socket (MDNSService::start) are what bring a
// query it sends back to its own socket, which answers it for a name it registered. Without them the query leaves on the default
// multicast route and the name is not resolved (on Linux a join on 127.0.0.1 hears nothing without the interface).

use super::*;
use std::ffi::c_void;
use std::os::raw::c_char;
use std::sync::mpsc::{channel, Sender};
use std::time;
use uuid::Uuid;

unsafe extern "C" fn query_resolved(data: *const c_void, _: *const c_char, _: *const c_char) -> () {
    let _ = (*(data as *const Sender<bool>)).send(true);
}

unsafe extern "C" fn query_timedout(data: *const c_void, _: *const c_char) -> () {
    let _ = (*(data as *const Sender<bool>)).send(false);
}

// Asks the service for the name and waits for its own verdict: resolved (true) or timedout (false). The time is only a net.
fn stealth_ask(service: &mut MDNSService, hostname: &str) -> bool {
    let (sender, verdict) = channel::<bool>();
    let callback = Callback {
        // leaked: the service may call back until it is stopped
        data: Box::into_raw(Box::new(sender)) as *const c_void,
        resolved: query_resolved,
        timedout: query_timedout,
    };
    service.query_hostname(callback, hostname);
    verdict
        .recv_timeout(time::Duration::from_secs(60))
        .expect("stuck: waiting for the mDNS service to call resolved or timedout for the query")
}

// Another socket of the host on port 5353, in the group on the loopback. It hears the groups it joins and no other: by default
// Linux (IP_MULTICAST_ALL) also delivers to a socket on 0.0.0.0 what goes to a group joined by any socket of the host.
fn stealth_listen_to(group: std::net::Ipv4Addr) -> std::net::UdpSocket {
    let listener = socket2::Socket::new(socket2::Domain::IPV4, socket2::Type::DGRAM, None).unwrap();
    listener.set_reuse_address(true).unwrap();
    #[cfg(not(target_os = "windows"))]
    listener.set_reuse_port(true).unwrap();
    let any = std::net::SocketAddr::from(([0, 0, 0, 0], 5353));
    listener.bind(&socket2::SockAddr::from(any)).unwrap();
    #[cfg(target_os = "linux")]
    listener.set_multicast_all_v4(false).unwrap();
    let listener = std::net::UdpSocket::from(listener);
    listener.join_multicast_v4(&group, &std::net::Ipv4Addr::LOCALHOST).unwrap();
    listener.set_read_timeout(Some(time::Duration::from_secs(60))).unwrap();
    listener
}

// Sends the datagram to the group on the loopback, port 5353.
fn stealth_send_to_group(group: std::net::Ipv4Addr, datagram: &[u8]) {
    let loopback = std::net::Ipv4Addr::LOCALHOST;
    let sender = std::net::UdpSocket::bind((loopback, 0)).unwrap();
    socket2::SockRef::from(&sender).set_multicast_if_v4(&loopback).unwrap();
    sender.set_multicast_loop_v4(true).unwrap();
    sender.send_to(datagram, (group, 5353)).unwrap();
}

// The datagrams carrying the label heard in the group up to a packet the test sends there now, which arrives after whatever had
// been sent before.
fn stealth_heard_so_far(listener: &std::net::UdpSocket, group: std::net::Ipv4Addr, label: &str) -> Vec<Vec<u8>> {
    let sentinel = Uuid::new_v4().as_hyphenated().to_string();
    stealth_send_to_group(group, sentinel.as_bytes());

    let mut buffer = [0u8; 9_000];
    let mut heard = Vec::new();
    loop {
        let (amt, _) = listener
            .recv_from(&mut buffer)
            .expect("stuck: waiting for the packet the test sent to the group");
        let datagram = &buffer[..amt];
        if datagram == sentinel.as_bytes() {
            return heard;
        }
        if datagram.windows(label.len()).any(|bytes| bytes == label.as_bytes()) {
            heard.push(datagram.to_vec());
        }
    }
}

// The verdict is the proof: without its own query back on its own socket the responder resolves at neither the first send nor
// the second one. How many times it sends depends on the service's own timer, so the sends are not counted.
#[test]
fn stealth_responder_on_the_loopback_hears_its_own_query() {
    let mut service = MDNSService::new();
    let addr = "127.0.0.1".parse().unwrap();
    service.start(vec![addr]).unwrap();

    let hostname = Uuid::new_v4().as_hyphenated().to_string() + ".local";
    service.register_hostname(&hostname, "192.168.44.9");
    let resolved = stealth_ask(&mut service, &hostname);
    service.stop();
    assert!(resolved, "the query of the responder did not come back to its own socket");
}

// On the loopback stealth_speak_through_first sets it on the socket, joins our group there and hands an empty list to the join
// loop of MDNSService::start, so the mDNS group is never joined; an empty list sets nothing.
#[test]
fn stealth_the_first_interface_of_the_list_is_the_one_set_on_the_socket() {
    let loopback: std::net::Ipv4Addr = "127.0.0.1".parse().unwrap();

    let socket = std::net::UdpSocket::bind((loopback, 0)).unwrap();
    let given = stealth_interface::stealth_speak_through_first(&socket, vec![loopback]);
    assert!(given.is_empty());
    assert_eq!(socket2::SockRef::from(&socket).multicast_if_v4().unwrap(), loopback);
    // a second join of a group is refused: ours is joined, the mDNS one is not
    assert!(socket.join_multicast_v4(&stealth_interface::STEALTH_LOOPBACK_GROUP, &loopback).is_err());
    assert!(socket.join_multicast_v4(&std::net::Ipv4Addr::new(224, 0, 0, 251), &loopback).is_ok());

    // An empty list sets nothing: the socket keeps the default interface.
    let other = std::net::UdpSocket::bind((loopback, 0)).unwrap();
    assert!(stealth_interface::stealth_speak_through_first(&other, Vec::new()).is_empty());
    assert_ne!(socket2::SockRef::from(&other).multicast_if_v4().unwrap(), loopback);
}

// With an interface of the network the list is handed back as it came, its first interface is the one set on the socket, and the
// group is Mozilla's; on the loopback it is ours, on the same port.
#[test]
fn stealth_off_the_loopback_the_group_is_the_mdns_one() {
    let loopback: std::net::Ipv4Addr = "127.0.0.1".parse().unwrap();
    // the address of the host on its default route: connecting a UDP socket sends nothing
    let route = std::net::UdpSocket::bind("0.0.0.0:0").unwrap();
    route.connect("192.0.2.1:9").unwrap();
    let real = match route.local_addr().unwrap().ip() {
        std::net::IpAddr::V4(ip) => ip,
        ip => panic!("not an IPv4 address: {}", ip),
    };
    assert!(!real.is_loopback() && !real.is_unspecified());
    let mdns = std::net::SocketAddr::from(([224, 0, 0, 251], 5353));

    let socket = std::net::UdpSocket::bind("0.0.0.0:0").unwrap();
    let list = vec![real, loopback];
    assert_eq!(stealth_interface::stealth_speak_through_first(&socket, list.clone()), list);
    assert_eq!(socket2::SockRef::from(&socket).multicast_if_v4().unwrap(), real);
    assert_eq!(stealth_interface::stealth_group_of(&socket, mdns), mdns);

    let on_loopback = std::net::UdpSocket::bind((loopback, 0)).unwrap();
    stealth_interface::stealth_speak_through_first(&on_loopback, vec![loopback]);
    let ours = std::net::SocketAddr::from((stealth_interface::STEALTH_LOOPBACK_GROUP, 5353));
    assert_eq!(stealth_interface::stealth_group_of(&on_loopback, mdns), ours);
}

// Another program of the host, in the mDNS group on the loopback, hears nothing of the responder while it registers a name and
// resolves it. Positive control, and the end of the listening: the packet the test sends to the group once the name is resolved,
// which arrives after whatever the responder had sent there.
#[test]
fn stealth_responder_on_the_loopback_sends_nothing_to_the_mdns_group() {
    let loopback: std::net::Ipv4Addr = "127.0.0.1".parse().unwrap();
    let mdns = std::net::Ipv4Addr::new(224, 0, 0, 251);

    let listener = stealth_listen_to(mdns);

    let mut service = MDNSService::new();
    service.start(vec![loopback]).unwrap();
    let label = Uuid::new_v4().as_hyphenated().to_string();
    let hostname = label.clone() + ".local";
    service.register_hostname(&hostname, "192.168.44.9");
    let resolved = stealth_ask(&mut service, &hostname);
    service.stop();
    assert!(resolved, "the responder did not resolve its own name");

    let of_the_responder = stealth_heard_so_far(&listener, mdns, &label).len();
    assert_eq!(of_the_responder, 0, "the responder sent its name to the mDNS group on the loopback");

    // What is counted is what goes to the mDNS group: the name sent to ours, which another socket of the host is in, is not, and
    // the name sent to the mDNS group is.
    let _member_of_ours = stealth_listen_to(stealth_interface::STEALTH_LOOPBACK_GROUP);
    stealth_send_to_group(stealth_interface::STEALTH_LOOPBACK_GROUP, hostname.as_bytes());
    stealth_send_to_group(mdns, hostname.as_bytes());
    let counted = stealth_heard_so_far(&listener, mdns, &label).len();
    assert_eq!(counted, 1, "the count is not of the datagrams sent to the mDNS group");
}
