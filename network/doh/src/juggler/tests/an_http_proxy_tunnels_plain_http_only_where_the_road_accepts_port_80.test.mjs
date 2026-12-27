// Behind an http or an https proxy of the session a plain-text http:// request is a tunnel only where the road of the proxy says it
// accepts the CONNECT to port 80 (`forms.port_80` is `accepted`: the answer the
// core measures with a twin CONNECT). The Juggler then sets ALWAYS_TUNNEL_VIA_PROXY (nsIProxyInfo.idl) on the proxy info it builds,
// where the proxy info of the session is born; necko turns it into RESOLVE_ALWAYS_TUNNEL (nsProxyInfo.cpp, nsProtocolProxyService.cpp)
// and the connection info into a CONNECT (UsingConnect). With any other value (`refused`, `unmeasured`, no `port_80`, no `forms`, no
// road at all, as in a record of the pingsender) there is no flag and necko sends the GET in the absolute form of Mozilla, as the
// retail does, so a proxy that refuses the CONNECT outside port 443 serves the page. SOCKS tunnels by nature and takes no flag; the UDP
// flag of a coherent SOCKS5 stays as it was.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { giveTheEngine } from './_exit_reflex.mjs';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const source = fs.readFileSync(path.join(TREE, 'juggler/SessionRoute.js'), 'utf8');

// The constants of nsIProxyInfo, read from the IDL itself: the test follows the number Mozilla gives, not a copy of it.
// Where the tree has netwerk/ (the job tree) the IDL is read as it is, and a missing file is an error that shows. The proof of the
// registry judges the test in a tree that holds only the union of the juggler/ folders of the series: there is no netwerk/ there,
// and the three constants are three distinct single bits as placeholders (the ones the IDL has today, so the line of the test that
// pins the tunnel flag to 1 << 1 holds on them too). SessionRoute.js reads the flags only from Ci.nsIProxyInfo
// (lines 121, 158, 170), never a number of its own, so the placeholders run the same code and the assertion on port 80 is the same;
// the numbers are compared with the IDL wherever the tree has it, that is in the job tree.
const idl = fs.existsSync(path.join(TREE, 'netwerk'))
  ? fs.readFileSync(path.join(TREE, 'netwerk/base/nsIProxyInfo.idl'), 'utf8')
  : null;
function constant(name, placeholder) {
  if (idl === null)
    return placeholder;
  const m = idl.match(new RegExp(`const\\s+unsigned\\s+(?:short|long)\\s+${name}\\s*=\\s*([^;]+);`));
  assert.ok(m, `${name} is declared in nsIProxyInfo.idl`);
  const shift = m[1].trim().match(/^1\s*<<\s*(\d+)$/);
  return shift ? 1 << Number(shift[1]) : Number(m[1].trim());
}
const ALWAYS_TUNNEL_VIA_PROXY = constant('ALWAYS_TUNNEL_VIA_PROXY', 1 << 1);
const CARRIES_COHERENT_UDP = constant('CARRIES_COHERENT_UDP', 1 << 2);
const TRANSPARENT_PROXY_RESOLVES_HOST = constant('TRANSPARENT_PROXY_RESOLVES_HOST', 1 << 0);
const FLAGS = 7; // aFlags in newProxyInfoWithAuth

function load(calls) {
  const code = source.replace(/^export function /gm, 'function ') + '\nthis.newProxyInfoFor = newProxyInfoFor;';
  const context = {
    Math, TextEncoder, btoa, String, Array, Uint8Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { calls.push(args); return { args }; },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return { init() {}, update(b, n) { h.update(Buffer.from(b.slice(0, n))); }, finish() { return h.digest('latin1'); } };
      } },
    },
    Ci: { nsIProxyInfo: { ALWAYS_TUNNEL_VIA_PROXY, CARRIES_COHERENT_UDP, TRANSPARENT_PROXY_RESOLVES_HOST }, nsICryptoHash: { SHA256: 3 } },
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it); the road of these records accepts addresses on IPv4, so no name goes to the proxy.
  giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return context.newProxyInfoFor;
}

// The road of a proxy, as the commands carry it: the forms all accepted; the UDP of the exit is the protocol value, `whole` or `none`.
const roadOf = (udp = 'none') => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: null, udp },
});

function flagsOf(proxy) {
  const calls = [];
  load(calls)({ host: 'gw', port: 3128, bypass: [], road: roadOf(), ...proxy });
  assert.equal(calls.length, 1);
  return calls[0][FLAGS];
}

test('an http or an https proxy whose road accepts the CONNECT to port 80 carries the tunnel flag, with or without credentials', () => {
  assert.equal(ALWAYS_TUNNEL_VIA_PROXY, 2, 'the flag of Mozilla is 1 << 1');
  for (const type of ['http', 'https']) {
    assert.equal(flagsOf({ type }), ALWAYS_TUNNEL_VIA_PROXY, `${type}: flags seen ${flagsOf({ type })}`);
    const withCredentials = flagsOf({ type, username: 'u', password: 'p' });
    assert.equal(withCredentials, ALWAYS_TUNNEL_VIA_PROXY, `${type} with credentials: flags seen ${withCredentials}`);
  }
});

test('an http or an https proxy whose road does not accept the CONNECT to port 80 carries no tunnel flag', () => {
  const cases = {
    'port_80 refused': { road: { ...roadOf(), forms: { name: 'accepted', address: 'accepted', port_80: 'refused' } } },
    'port_80 unmeasured': { road: { ...roadOf(), forms: { name: 'accepted', address: 'accepted', port_80: 'unmeasured' } } },
    'forms without port_80': { road: { ...roadOf(), forms: { name: 'accepted', address: 'accepted' } } },
    'road without forms': { road: { exit: roadOf().exit } },
    'record without a road': { road: undefined },
  };
  for (const type of ['http', 'https'])
    for (const [name, fields] of Object.entries(cases)) {
      const flags = flagsOf({ type, ...fields });
      assert.equal(flags & ALWAYS_TUNNEL_VIA_PROXY, 0, `${type}, ${name}: no tunnel flag, flags seen ${flags}`);
      assert.equal(flags, 0, `${type}, ${name}: no flag at all, flags seen ${flags}`);
    }
});

// No MASQUE and no HTTP/3 proxy reaches buildProxyInfo: the commands admit only http, https, socks and socks4 (protocol/Protocol.js,
// the two `type: t.Enum([...])` of Browser.setBrowserProxy and Browser.setContextProxy), and newProxyInfoWithAuth knows no other type
// (nsProtocolProxyService.cpp, `types`). A test of the flag for such a type would test a road no session has.
test('a SOCKS proxy never carries the tunnel flag', () => {
  for (const type of ['socks', 'socks4']) {
    assert.equal(flagsOf({ type }) & ALWAYS_TUNNEL_VIA_PROXY, 0, type);
    assert.equal(flagsOf({ type, username: 'u', password: 'p' }) & ALWAYS_TUNNEL_VIA_PROXY, 0, `${type} with credentials`);
  }
});

test('the UDP flag of a SOCKS5 with its UDP whole is as it was, alone; an http proxy never takes it', () => {
  assert.equal(flagsOf({ type: 'socks', road: roadOf('whole') }), CARRIES_COHERENT_UDP);
  assert.equal(flagsOf({ type: 'socks', road: roadOf('none') }), 0);
  for (const type of ['http', 'https'])
    for (const udp of ['whole', 'none'])
      assert.equal(flagsOf({ type, road: roadOf(udp) }), ALWAYS_TUNNEL_VIA_PROXY, `${type} with udp ${udp}: the tunnel flag only, flags seen ${flagsOf({ type, road: roadOf(udp) })}`);
});
