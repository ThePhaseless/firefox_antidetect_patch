// TRRServiceChannel has no auth provider, so the 407 on the DoH CONNECT is never
// answered; it sends the Proxy-Authorization of the nsIProxyInfo instead
// (TRRServiceChannel.cpp). So the proxy info of the DoH server, of an http/https
// proxy with credentials, carries a `Basic` header built from the UTF-8 bytes of
// user:pass. The proxy info of every other channel carries none: Mozilla applies
// the header of a proxy info to the channel of a page before its first request
// when the proxy is of type https (nsHttpChannelAuthProvider.cpp:1595-1608), and
// the retail makes that request with no credentials and answers the 407 with the
// scheme the proxy offers.
// SOCKS authenticates in its own handshake and keeps the header empty.
// Credentials are never printed here.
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
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => { calls.push(args); return { args }; },
      }) },
      // nsICryptoHash, enough for the isolation key of an http proxy.
      '@mozilla.org/security/hash;1': { createInstance: () => {
        const h = crypto.createHash('sha256');
        return { init() {}, update(b, n) { h.update(Buffer.from(b.slice(0, n))); }, finish() { return h.digest('latin1'); } };
      } },
    },
    Ci: { nsIProxyInfo: { ALWAYS_TUNNEL_VIA_PROXY: 2 }, nsICryptoHash: { SHA256: 3 } },  // ALWAYS_TUNNEL_VIA_PROXY: nsIProxyInfo.idl, 1 << 1
  };
  // The engine answers for a SOCKS record (SessionRoute.js asks it); the road of these records accepts addresses on IPv4: no name goes to the proxy.
  giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return context.newProxyInfoFor;
}

const AUTH_HEADER = 5; // aProxyAuthorizationHeader in newProxyInfoWithAuth
const ISOLATION_KEY = 6; // aConnectionIsolationKey in newProxyInfoWithAuth
const basic = (s) => 'Basic ' + Buffer.from(s, 'utf8').toString('base64');

test('the proxy info of the DoH server of an http and of an https proxy with credentials carries a Basic header', () => {
  const calls = [];
  const newProxyInfoFor = load(calls);
  newProxyInfoFor({ type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'u', password: 'p' }, true);
  newProxyInfoFor({ type: 'https', host: 'gw', port: 443, road: ROAD, username: 'u', password: 'p' }, true);
  assert.equal(calls[0][AUTH_HEADER], basic('u:p'));
  assert.equal(calls[1][AUTH_HEADER], basic('u:p'));
  // The credentials themselves still stay out of the endpoint (necko refuses them).
  for (const args of calls)
    assert.deepEqual([args[3], args[4]], ['', '']);
});

test('the proxy info of a page of an http and of an https proxy with credentials carries no header: the first request goes out without credentials and the 407 is answered', () => {
  const calls = [];
  const newProxyInfoFor = load(calls);
  const http = { type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'u', password: 'p' };
  const https = { type: 'https', host: 'gw', port: 443, road: ROAD, username: 'u', password: 'p' };
  newProxyInfoFor(http);
  newProxyInfoFor(https);
  // The same records, asked for the DoH server, do carry it: the two infos of a record are not one.
  newProxyInfoFor(http, true);
  newProxyInfoFor(https, true);
  assert.deepEqual(calls.map(args => args[AUTH_HEADER]), ['', '', basic('u:p'), basic('u:p')]);
  // The page keeps the isolation key (C++ reads it as "this proxy has credentials": no speculative CONNECT without them).
  for (const args of calls)
    assert.match(args[ISOLATION_KEY], /^[0-9a-f]{64}$/);
});

test('no credentials, no header', () => {
  const calls = [];
  const newProxyInfoFor = load(calls);
  newProxyInfoFor({ type: 'http', host: 'gw', port: 3128, road: ROAD });
  newProxyInfoFor({ type: 'https', host: 'gw', port: 443, road: ROAD, username: '', password: '' });
  newProxyInfoFor({ type: 'http', host: 'gw', port: 3128, road: ROAD }, true);
  newProxyInfoFor({ type: 'https', host: 'gw', port: 443, road: ROAD, username: '', password: '' }, true);
  for (const args of calls) {
    assert.equal(args[AUTH_HEADER], '');
    assert.equal(args[ISOLATION_KEY], '');
  }
});

test('a user without a password still sends user: to the DoH server', () => {
  const calls = [];
  load(calls)({ type: 'http', host: 'gw', port: 1, road: ROAD, username: 'u' }, true);
  assert.equal(calls[0][AUTH_HEADER], basic('u:'));
});

test('SOCKS credentials travel in the handshake and the header stays empty', () => {
  const calls = [];
  const newProxyInfoFor = load(calls);
  newProxyInfoFor({ type: 'socks', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' });
  newProxyInfoFor({ type: 'socks4', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' });
  newProxyInfoFor({ type: 'socks', host: 'gw', port: 1080, road: ROAD, username: 'u', password: 'p' }, true);
  for (const args of calls) {
    assert.equal(args[AUTH_HEADER], '');
    assert.deepEqual([args[3], args[4]], ['u', 'p']);
  }
});

test('non-ASCII characters are encoded as UTF-8, not as Latin-1', () => {
  const calls = [];
  load(calls)({ type: 'http', host: 'gw', port: 1, road: ROAD, username: 'üser', password: 'pässwörd€' }, true);
  const header = calls[0][AUTH_HEADER];
  assert.equal(header, basic('üser:pässwörd€'));
  const decoded = Buffer.from(header.slice('Basic '.length), 'base64');
  assert.equal(decoded.toString('utf8'), 'üser:pässwörd€');
});
