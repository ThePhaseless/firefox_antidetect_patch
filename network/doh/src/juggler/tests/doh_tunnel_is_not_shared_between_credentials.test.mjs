// The DoH CONNECT tunnel is kept alive and reused by its connection hash key.
// For an http/https proxy that key has the proxy's type, host and port but not
// the Proxy-Authorization header (ProxyUsername/ProxyPassword stay empty: necko
// refuses credentials in the endpoint). Two browser contexts with the SAME
// proxy endpoint and DIFFERENT credentials would therefore share a tunnel, and
// one context's names would leave under another's credentials. So the proxy
// info carries a connection isolation key made of a digest of the credentials
// (never the credentials), and the TRR channel's connection info carries the
// origin attributes of the lookup's context.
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

// The road of a proxy record, as the commands carry it: the forms all accepted, IPv4 and no IPv6, no UDP.
const ROAD = {
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: null, udp: 'none' },
};

function load(calls) {
  const code = source.replace(/^export function /gm, 'function ') +
      '\nthis.newProxyInfoFor = newProxyInfoFor;';
  const context = {
    Math, TextEncoder, btoa, String, Uint8Array, Array,
    Ci: { nsIProxyInfo: { ALWAYS_TUNNEL_VIA_PROXY: 2 }, nsICryptoHash: { SHA256: 3 } },  // ALWAYS_TUNNEL_VIA_PROXY: nsIProxyInfo.idl, 1 << 1
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { calls.push(args); return { args }; },
      }) },
      // nsICryptoHash: update(bytes, length), finish(false) -> binary string.
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return {
          init() {},
          update(bytes, length) { h.update(Buffer.from(bytes.slice(0, length))); },
          finish() { return h.digest('latin1'); },
        };
      } },
    },
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it); the road of these records accepts addresses on IPv4: no name goes to the proxy.
  giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return context.newProxyInfoFor;
}

const ISOLATION_KEY = 6; // aConnectionIsolationKey in newProxyInfoWithAuth
const sha256 = s => crypto.createHash('sha256').update(s, 'utf8').digest('hex');

test('same endpoint, different credentials: different isolation keys', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'a', password: 'x' });
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'b', password: 'x' });
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'a', password: 'y' });
  const keys = calls.map(c => c[ISOLATION_KEY]);
  assert.equal(new Set(keys).size, 3);
  for (const k of keys)
    assert.match(k, /^[0-9a-f]{64}$/);
});

test('the key is the SHA-256 of user NUL pass, so "a"+"bc" is not "ab"+"c"', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'https', host: 'gw', port: 443, road: ROAD, username: 'a', password: 'bc' });
  f({ type: 'https', host: 'gw', port: 443, road: ROAD, username: 'ab', password: 'c' });
  assert.equal(calls[0][ISOLATION_KEY], sha256('a\0bc'));
  assert.equal(calls[1][ISOLATION_KEY], sha256('ab\0c'));
  assert.notEqual(calls[0][ISOLATION_KEY], calls[1][ISOLATION_KEY]);
});

test('same credentials, same key (records of two contexts share a tunnel only then)', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'u', password: 'p' });
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'u', password: 'p' });
  assert.equal(calls[0][ISOLATION_KEY], calls[1][ISOLATION_KEY]);
});

test('no credentials: empty key', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD });
  f({ type: 'https', host: 'gw', port: 443, road: ROAD, username: '', password: '' });
  assert.equal(calls[0][ISOLATION_KEY], '');
  assert.equal(calls[1][ISOLATION_KEY], '');
});

// The connection info of a connection to the DoH server has the same hash key whether its proxy info holds the Proxy-Authorization header
// or not (the key has the isolation key, not the header), so the proxy info of the DoH server must carry a key no proxy info of a page has:
// a CONNECT written for the entry from a connection info with no header (DnsAndConnectSocket.cpp:709, :739) goes out without it.
// Red on the old code: the proxy info of the DoH server had the key of the page.
test('the proxy info of the DoH server has an isolation key of its own, the one of a page does not change', () => {
  for (const type of ['http', 'https']) {
    const calls = [];
    const f = load(calls);
    const proxy = { type, host: 'gw', port: 3128, road: ROAD, username: 'u', password: 'p' };
    f(proxy, false);
    f(proxy, true);
    const [page, doh] = calls.map(c => c[ISOLATION_KEY]);
    assert.equal(page, sha256('u\0p'), type);
    assert.equal(doh, sha256(sha256('u\0p') + '\0doh'), type);
    assert.notEqual(page, doh, type);
    assert.match(doh, /^[0-9a-f]{64}$/);
  }
});

test('the key of the DoH server follows the credentials too, and is empty where the page has none', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'a', password: 'x' }, true);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'b', password: 'x' }, true);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'a', password: 'x' }, true);
  f({ type: 'http', host: 'gw', port: 3128, road: ROAD }, true);
  f({ type: 'socks', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' }, true);
  const keys = calls.map(c => c[ISOLATION_KEY]);
  assert.notEqual(keys[0], keys[1]);
  assert.equal(keys[0], keys[2]);
  assert.equal(keys[3], '');
  assert.equal(keys[4], '');
  assert.match(keys[0], /^[0-9a-f]{64}$/);
});

test('SOCKS is unaffected: its credentials are in the endpoint and in the hash key already', () => {
  const calls = [];
  const f = load(calls);
  f({ type: 'socks', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' });
  f({ type: 'socks4', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' });
  for (const c of calls)
    assert.equal(c[ISOLATION_KEY], '');
});

test('the key never contains the credentials', () => {
  const calls = [];
  load(calls)({ type: 'http', host: 'gw', port: 1, road: ROAD, username: 'abcdef', password: 'f00dcafe' });
  const key = calls[0][ISOLATION_KEY];
  assert.ok(!key.includes('abcdef') && !key.includes('f00dcafe'));
  assert.ok(!JSON.stringify(calls[0][3]).includes('f00dcafe'));
});

test('the TRR connection info carries the origin attributes of the lookup context', () => {
  const text = fs.readFileSync(path.join(TREE, 'netwerk/protocol/http/TRRServiceChannel.cpp'), 'utf8');
  const begin = text.slice(text.indexOf('nsresult TRRServiceChannel::BeginConnect()'));
  const body = begin.slice(0, begin.indexOf('\n}\n'));
  // The attributes of the lookup's context, from the load info of the channel, are given by one function of ours to the
  // connection info and to the alternative service mapping, in place of the default ones (two Mozilla lines rewritten).
  assert.match(body, /new nsHttpConnectionInfo\(\s*host, port, ""_ns, mUsername, proxyInfo, StealthTRRConnectionAttributes\(this, OriginAttributes\(\)\), isHttps\);  \/\/ STEALTH-HOOK\(network\/doh\)/);
  assert.match(body, /mapping->GetConnectionInfo\(getter_AddRefs\(mConnectionInfo\), proxyInfo,\s+StealthTRRConnectionAttributes\(this, OriginAttributes\(\)\)\);  \/\/ STEALTH-HOOK\(network\/doh\)/);
  // The only connection infos of the channel are those two, and none is made with the default attributes alone.
  assert.equal(body.split('new nsHttpConnectionInfo(').length - 1, 1);
  assert.doesNotMatch(body, /proxyInfo, OriginAttributes\(\), isHttps\)/);
  assert.doesNotMatch(body, /stealthAttrs/);
  const header = fs.readFileSync(path.join(TREE, 'netwerk/ipc/StealthTRRContext.h'), 'utf8');
  assert.match(header, /OriginAttributes StealthTRRConnectionAttributes\(\s*nsIChannel\* aChannel, const OriginAttributes& aUpstream\);/);
  const code = fs.readFileSync(path.join(TREE, 'netwerk/ipc/StealthTRRContext.cpp'), 'utf8');
  assert.match(code, /return StealthTRRContextOfLoadInfo\(loadInfo\)\.valueOr\(aUpstream\);/);
});
