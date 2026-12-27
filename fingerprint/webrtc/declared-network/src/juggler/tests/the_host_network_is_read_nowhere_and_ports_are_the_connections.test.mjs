// The network WebRTC gathers on is declared by the core, never read from the host (nr_stealth_network.h). Mozilla's code
// that reads the host stays in the tree, as it is in the tag, and is made unreachable at its only entry. These checks
// assert THAT ENTRY, so a second one added by a later Mozilla version fails them (the behaviour is asserted by the gtests
// of the suite StealthDeclaredNetwork, which the candidate's filter runs):
//
//   * the interfaces: the OS enumerators (addrs-win32, addrs-netlink, addrs-bsd) define stun_getaddrs_filtered, and
//     nothing calls it: nr_stun_get_addrs asks the declaration (nr_stealth_declared_addrs); no other source of the
//     transport tree reads the adapters of the host;
//   * the default address: the route probe (nr_ice_get_default_address) has one caller, nr_ice_get_default_local_address,
//     whose first statement is the guard that answers; that function is called only by nr_ice_set_local_addresses;
//   * the host UDP ports: the socket factory of every NrIceCtx calls nr_socket_local_create, which is ours; the body of
//     Mozilla's function, renamed, is called by it alone;
//   * the IPv6 host address: the declaration is two fields (v4, v6) and has no address of the machine's IPv6 (no prefix, no
//     identifier drawn at random); the list has a placeholder for it, which one guard, the first statement of
//     nr_ice_set_local_addresses, replaces with the address of the exit that the road of the PeerConnection carries, before
//     Mozilla's filter.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const TRANSPORT = 'dom/media/webrtc/transport';
const STUN = TRANSPORT + '/third_party/nICEr/src/stun/';
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const MARK = '// STEALTH-HOOK(fingerprint/webrtc/declared-network)';
// The guard of the IPv6 host address, as it is in ice_ctx.cpp (the line, with its end of line).
const GUARD = '    if (int rv; nr_stealth_exit_addrs_guard(ctx, stun_addrs, stun_addr_ct, &rv)) return rv;  ' + MARK + '\n';

// Every C and C++ source and header of the transport tree that exists in this checkout.
const sources = [];
const walk = dir => {
  const abs = path.join(TREE, dir);
  if (!fs.existsSync(abs)) return;
  for (const entry of fs.readdirSync(abs, { withFileTypes: true })) {
    const rel = dir + '/' + entry.name;
    if (entry.isDirectory()) walk(rel);
    else if (/\.(c|cc|cpp|h|mm)$/.test(entry.name)) sources.push(rel);
  }
};
walk(TRANSPORT);
const filesMentioning = re => sources.filter(rel => re.test(read(rel))).sort();

const ENUMERATORS = ['bsd', 'netlink', 'netlink-wireless', 'win32']
  .flatMap(os => [STUN + 'addrs-' + os + '.cpp', STUN + 'addrs-' + os + '.h'])
  .filter(rel => fs.existsSync(path.join(TREE, rel)));

test('the OS enumerators are in the tree, and only they name stun_getaddrs_filtered: nothing calls it', () => {
  // nr_stun_get_addrs (addrs.cpp) does not call it, so the enumerators never run; a caller added by a later Mozilla
  // version, anywhere, is a file in this list.
  assert.equal(ENUMERATORS.length, 7, 'the enumerators are in the tree, as in the tag: the code that must not run is the code that is there');
  const named = filesMentioning(/\bstun_getaddrs_filtered\b/);
  for (const rel of named) assert.ok(ENUMERATORS.includes(rel), rel + ' names stun_getaddrs_filtered');
  assert.doesNotMatch(read(STUN + 'addrs.cpp'), /\bstun_getaddrs_filtered\b/);
});

test('no other source of the transport tree reads the adapters of the host', () => {
  const readers = filesMentioning(/\b(GetAdaptersAddresses|getifaddrs|NETLINK_ROUTE|RTM_GETADDR)\b/);
  for (const rel of readers) assert.ok(ENUMERATORS.includes(rel), rel + ' reads the adapters of the host');
});

test('nr_stun_get_addrs asks the declaration, in one line, and nothing else of nICEr does', () => {
  const addrs = read(STUN + 'addrs.cpp');
  assert.equal(addrs.split('\n').filter(l => l === '    _status = nr_stealth_declared_addrs(addrs, maxaddrs, count);  ' + MARK).length, 1);
  const callers = filesMentioning(/\bnr_stealth_declared_addrs\s*\(/)
    .filter(rel => !rel.startsWith(TRANSPORT + '/test/') && rel !== TRANSPORT + '/nr_stealth_network.cpp');
  assert.deepEqual(callers, [STUN + 'addrs.cpp', STUN + 'nr_stealth_addrs.h', TRANSPORT + '/nr_stealth_network.h'].sort());
});

test('the route probe has one caller, whose first statement is the guard; that caller is called by nr_ice_set_local_addresses only', () => {
  const text = read(TRANSPORT + '/third_party/nICEr/src/ice/ice_ctx.cpp');
  assert.equal(text.match(/\bnr_ice_get_default_address\s*\(/g).length, 2, 'the definition and one call');
  const fn = text.match(/static int nr_ice_get_default_local_address\([^)]*\)\n  \{\n([\s\S]*?)\n  \}\n/)[1];
  assert.match(fn,
    /^    int r,_status;\n    nr_transport_addr default_addr;\n    int i;\n\n    if \(int rv; nr_stealth_default_local_address_guard\(ctx, ip_version, addrs, addr_ct, addrp, &rv\)\) return rv;  \/\/ STEALTH-HOOK\(fingerprint\/webrtc\/declared-network\)\n    if \(\(r=nr_ice_get_default_address\(ctx, ip_version, &default_addr\)\)\)/);
  // Its callers: the three of nr_ice_set_local_addresses, none elsewhere.
  const setter = text.slice(text.indexOf('int nr_ice_set_local_addresses('), text.indexOf('int nr_ice_set_target_for_default_local_address_lookup('));
  const total = text.match(/\bnr_ice_get_default_local_address\s*\(/g).length;
  const inSetter = setter.match(/\bnr_ice_get_default_local_address\s*\(/g).length;
  assert.equal(inSetter, 3);
  assert.equal(total, inSetter + 1, 'the definition and the three calls of nr_ice_set_local_addresses');
  // The family of the page's server is chosen in the guard, so the argument at the call is Mozilla's.
  assert.match(setter, /ctx, ctx->target_for_default_local_address_lookup->ip_version,\n/);
  // The one thing of ours in the setter is the guard of the exit's IPv6 address (the test below).
  assert.ok(setter.includes(GUARD), 'the guard of the IPv6 host address is in nr_ice_set_local_addresses');
  assert.doesNotMatch(setter.replace(GUARD, ''), /nr_stealth_/);
});

test('nr_socket_local_create is ours, and the body of Mozilla\'s function is called by it alone', () => {
  const own = read(TRANSPORT + '/nr_stealth_network.cpp');
  assert.equal(own.match(/\nint nr_socket_local_create\(/g).length, 1);
  assert.ok(own.includes('StealthPorts().NextAvailable('), 'the ports of the connection');
  const mozilla = read(TRANSPORT + '/nricectx.cpp');
  assert.doesNotMatch(mozilla, /\nint nr_socket_local_create\(/);
  assert.match(mozilla, /\nint nr_socket_local_create_Mozilla\(void\* obj, nr_transport_addr\* addr,  \/\/ STEALTH-HOOK\(fingerprint\/webrtc\/declared-network\)\n/);
  // The context's socket factory names the function that is ours (nr_socket_local.h declares it).
  assert.match(mozilla, /ctx_socket_factory_vtbl = \{nr_socket_local_create,/);
  const callers = filesMentioning(/\bnr_socket_local_create_Mozilla\b/).sort();
  assert.deepEqual(callers, [TRANSPORT + '/nr_stealth_network.cpp', TRANSPORT + '/nr_stealth_network.h', TRANSPORT + '/nricectx.cpp']);
  // Nobody else takes a port of the connection: the one entry is the wrapper.
  assert.deepEqual(filesMentioning(/\bStealthPorts\s*\(/).filter(rel => !rel.startsWith(TRANSPORT + '/test/')),
    [TRANSPORT + '/nr_stealth_network.cpp', TRANSPORT + '/nricectx.h']);
});

test('the declaration is two fields: no prefix is read, no identifier is drawn, no p6 is parsed', () => {
  const own = read(TRANSPORT + '/nr_stealth_network.cpp');
  for (const gone of [/\bPrefixOf\b/, /\bProcessIid\b/, /\bkIid\b/, /\baIid\b/, /Field\(aDecl, "p6"/, /StealthApplyDeclaredIPFamily/]) {
    assert.doesNotMatch(own, gone);
  }
  assert.match(own, /if \(fields != 2 \|\| !Field\(aDecl, "v4", v4, sizeof\(v4\)\) \|\| !Field\(aDecl, "v6", v6, sizeof\(v6\)\) \|\|/);
  // The IPv6 entry is the unspecified address, a placeholder that is never an address of the machine.
  assert.match(own, /constexpr char kUnspecifiedV6\[\] = "::";/);
  assert.match(own, /bool hasV4 = strcmp\(v4, "none"\) != 0;/);
  // The form of the placeholder is written once, in the function the launch's list and the list of a context both take it from.
  assert.match(own, /\nextern "C" int nr_stealth_ipv6_placeholder\(nr_local_addr\* aOut\) \{\n  return Fill\(kUnspecifiedV6, NR_ADDR_FLAG_TEMPORARY, aOut\);\n\}\n/);
  assert.equal(own.match(/Fill\(kUnspecifiedV6/g).length, 1);
  assert.match(own, /if \(nr_stealth_ipv6_placeholder\(&entries\[n\]\)\) \{/);
  assert.match(read(TRANSPORT + '/nr_stealth_network.h'), /\nint nr_stealth_ipv6_placeholder\(struct nr_local_addr_\* out\);\n/);
  const guard = read(TRANSPORT + '/StealthExitReflex.cpp');
  assert.match(guard, /nr_stealth_ipv6_placeholder\(&entry\)/);
  assert.doesNotMatch(guard, /kUnspecifiedV6|NR_ADDR_FLAG_TEMPORARY|"::"/);
  // No source of the transport tree names what is gone.
  assert.deepEqual(filesMentioning(/\b(ProcessIid|PrefixOf|StealthApplyDeclaredIPFamily(FromEnvironment)?)\b/), []);
});

test('the IPv6 host address is born in one guard, the first statement of nr_ice_set_local_addresses, before the filter of Mozilla', () => {
  const text = read(TRANSPORT + '/third_party/nICEr/src/ice/ice_ctx.cpp');
  const start = text.indexOf('int nr_ice_set_local_addresses(');
  const body = text.slice(start, text.indexOf('int nr_ice_set_target_for_default_local_address_lookup('));
  assert.equal(text.split('\n').filter(l => l + '\n' === GUARD).length, 1, 'one guard in ice_ctx.cpp');
  assert.ok(body.includes('    int default_addr_ct = 0;\n\n' + GUARD + '    if (!stun_addrs || !stun_addr_ct) {'),
    'the guard is the first statement, after the declarations');
  // Before Mozilla's filter: the filter judges the true address.
  assert.ok(body.indexOf(GUARD) < body.indexOf('nr_stun_filter_addrs('));
  // The definition is ours and in one place; the declaration the guard has is the one of nr_stealth_addrs.h.
  assert.deepEqual(filesMentioning(/\bnr_stealth_exit_addrs_guard\s*\(/).filter(rel => !rel.startsWith(TRANSPORT + '/test/')),
    [TRANSPORT + '/third_party/nICEr/src/ice/ice_ctx.cpp', STUN + 'nr_stealth_addrs.h', TRANSPORT + '/StealthExitReflex.cpp'].sort());
  const reflex = read(TRANSPORT + '/StealthExitReflex.cpp');
  assert.match(reflex, /\nextern "C" int nr_stealth_exit_addrs_guard\(nr_ice_ctx\* aCtx, nr_local_addr\* aAddrs, int aCount, int\* aStatus\) \{/);
  // It makes the list and gives it to Mozilla's own function: the second call finds the sign of the guard and returns 0.
  assert.match(reflex, /\*aStatus = nr_ice_set_local_addresses\(aCtx, out\.data\(\), static_cast<int>\(out\.size\(\)\)\);/);
  // The exit is the one of the PeerConnection's proxy config, and its IPv6 is the one fact of the context.
  assert.match(reflex, /net::StealthContextHasIPv6\(userContextId\)/);
  assert.match(reflex, /StealthIceResolverAttributes\(\*config\)\.mUserContextId/);
});

test('the guard is built with the transport: stealth.build is included and lists its source', () => {
  assert.match(read(TRANSPORT + '/common.build'), /\ninclude\("\/dom\/media\/webrtc\/transport\/stealth\.build"\)  # STEALTH-HOOK\(fingerprint\/webrtc\/declared-network\)\n/);
  assert.match(read(TRANSPORT + '/stealth.build'), /\ntransport_lcppsrcs \+= \[[^\]]*"StealthExitReflex\.cpp",/);
});

test('the pool of UDP associations of a relay is keyed by the one struct of a proxy', () => {
  const layer = read('netwerk/socket/nsSOCKSUDPIOLayer.cpp');
  assert.equal(layer.split('\n').filter(l => l === '  const PcUdpSocks5Info& key = info;').length, 1, 'the pool of a socket is keyed by the answer of the lookup');
  assert.equal(read('netwerk/socket/StealthPcUdpProxy.h').split('\nstruct PcUdpSocks5Info {\n').length, 2);
  assert.doesNotMatch(layer, /\bstruct \w*(Key|Socks5)\w* \{\n\s*nsCString mHost;/);
});
