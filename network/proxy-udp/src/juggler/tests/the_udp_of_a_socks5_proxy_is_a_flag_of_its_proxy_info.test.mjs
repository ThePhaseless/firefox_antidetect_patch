// The engine carries the UDP of a PeerConnection and of HTTP/3 only through a SOCKS5 proxy the session measured coherent
// (the core's `road.exit.udp: 'whole'` on Browser.setBrowserProxy / Browser.setContextProxy). The Juggler says so with ONE flag of the
// nsIProxyInfo it already builds (CARRIES_COHERENT_UDP, 1 << 2 in nsIProxyInfo.idl); the engine reads it in PcUdpProxy and in the
// layer of an HTTP/3 socket. Absent, 'no' and 'unmeasured' are the same: no flag, a router that drops the UDP.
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

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'SessionRoute.js'), 'utf8');
const CARRIES_COHERENT_UDP = 4;   // nsIProxyInfo.idl: 1 << 2
// The tunnel flag of an http or https proxy, as the IDL of Mozilla says it (1 << 1): the test follows the number, not a copy of it.
const ALWAYS_TUNNEL_VIA_PROXY = 1 << Number(fs.readFileSync(path.join(JUGGLER, '..', 'netwerk/base/nsIProxyInfo.idl'), 'utf8')
    .match(/ALWAYS_TUNNEL_VIA_PROXY\s*=\s*1\s*<<\s*(\d+)\s*;/)[1]);

// The road of a proxy, as the commands carry it: the forms all accepted; the UDP of the exit is `whole` where the core said coherent.
const roadOf = udp => ({
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: null, udp: udp === 'coherent' ? 'whole' : 'none' },
});

function load(calls) {
  const code = source.replace(/^export function /gm, 'function ') + '\nthis.newProxyInfoFor = newProxyInfoFor;';
  const context = {
    Math, TextEncoder, btoa, String, Array,
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { calls.push(args); return { args }; },
      }) },
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return { init() {}, update(b, n) { h.update(Buffer.from(b.slice(0, n))); }, finish() { return h.digest('latin1'); } };
      } },
    },
    Ci: { nsIProxyInfo: { TRANSPARENT_PROXY_RESOLVES_HOST: 1, CARRIES_COHERENT_UDP, ALWAYS_TUNNEL_VIA_PROXY }, nsICryptoHash: { SHA256: 3 } },
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it); the road of these records accepts addresses on IPv4: no name goes to the proxy.
  giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return context.newProxyInfoFor;
}

const flagsOf = (calls) => calls.map((args) => args[7]);

test("a SOCKS5 proxy declared 'coherent' carries the flag, and only the flag", () => {
  const calls = [];
  load(calls)({ type: 'socks', host: 'gw', port: 1080, bypass: [], road: roadOf('coherent') });
  assert.deepEqual(flagsOf(calls), [CARRIES_COHERENT_UDP]);
});

test("'no', 'unmeasured' and an absent field are the same: no flag", () => {
  for (const udp of ['no', 'unmeasured', undefined]) {
    const calls = [];
    load(calls)({ type: 'socks', host: 'gw', port: 1080, bypass: [], road: roadOf(udp) });
    assert.deepEqual(flagsOf(calls), [0], String(udp));
  }
});

test('a proxy that is not SOCKS5 never carries the flag, whatever the field says: socks4 has no flag, an http or https proxy the tunnel flag only', () => {
  for (const [type, flags] of [['http', ALWAYS_TUNNEL_VIA_PROXY], ['https', ALWAYS_TUNNEL_VIA_PROXY], ['socks4', 0]]) {
    const calls = [];
    load(calls)({ type, host: 'gw', port: 3128, bypass: [], road: roadOf('coherent') });
    assert.deepEqual(flagsOf(calls), [flags], type);
    assert.equal(flagsOf(calls)[0] & CARRIES_COHERENT_UDP, 0, `${type}: not the UDP flag`);
  }
});

test('the two commands carry the field to the registry', () => {
  const handler = fs.readFileSync(path.join(JUGGLER, 'protocol', 'BrowserHandler.js'), 'utf8');
  assert.match(handler, /\['Browser\.setBrowserProxy'\]\(\{[^}]*\broad\b[^}]*\}\)[\s\S]*?setBrowserProxy\(\{[^}]*\broad\b/);
  assert.match(handler, /\['Browser\.setContextProxy'\]\(\{[^}]*\broad\b[^}]*\}\)[\s\S]*?setProxy\(\{[^}]*\broad\b/);
  const protocol = fs.readFileSync(path.join(JUGGLER, 'protocol', 'Protocol.js'), 'utf8');
  // The field is declared in the two commands that carry a proxy (the road of the third, setNoBrowserProxy, has no proxy), and the UDP of the
  // exit is one enum of the road they share.
  const commandOf = name => {
    const from = protocol.indexOf(`'${name}': {`);
    assert.ok(from >= 0, name);
    return protocol.slice(from, protocol.indexOf('\n    },\n', from));
  };
  assert.equal([commandOf('setBrowserProxy'), commandOf('setContextProxy')].filter(text => /\n        road: browserTypes\.Road,\n/.test(text)).length, 2);
  assert.equal((protocol.match(/udp: t\.Enum\(\['whole', 'none'\]\)/g) || []).length, 1);
});
