// SessionRoute.proxyInfoForChannel(proxy, channel) is the one rule that picks the proxy info of a channel: the DoH service channel (the
// request for the DoH server itself, an nsIHttpChannelInternal whose isTRRServiceChannel is true) gets the proxy info built for the DoH
// server, which behind an http or https proxy with credentials carries the preemptive Proxy-Authorization (Basic) of its proxy; any
// other channel gets the one built for a page, with none (proxyAuthorizationHeaderFor).
//
// The pingsender task used to build ONE proxy info, the page one, and to hand it to every channel, the DoH channel of the resolver
// included: the proxy answered 407 to the DoH request, the resolver went round TRR-only (nsHostResolver.cpp) until the core closed the task
// after its grace. The task now asks this function, as the browser's filter (NetworkObserver.js) does; the test of the text of the task
// itself, on the stubs of the platform, is the_pingsender_filter_gives_the_doh_channel_the_proxy_authorization.test.mjs (it reads files
// outside juggler/, so it runs in the tree of the whole source). This one reads only juggler/, which is the tree the registry proves in.
// The credentials are made up for the test.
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
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');

const AUTHORIZATION = 5; // aProxyAuthorizationHeader in newProxyInfoWithAuth

const ROAD = {
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: null, udp: 'none' },
};
const PROXY = { type: 'http', host: 'gw', port: 3128, road: ROAD, username: 'some-user', password: 'some-secret' };
const BASIC = 'Basic ' + Buffer.from('some-user:some-secret').toString('base64');

// SessionRoute.js on stubs of the platform: `proxyInfoForChannel` is whatever the file has under that name (undefined on a file without it).
function load() {
  const code = read('juggler/SessionRoute.js').replace(/^export function /gm, 'function ') +
      "\nthis.proxyInfoForChannel = typeof proxyInfoForChannel === 'function' ? proxyInfoForChannel : undefined;";
  const context = {
    Math, TextEncoder, btoa, String, Uint8Array, Array,
    Ci: {
      nsIHttpChannelInternal: class {},
      nsIProxyInfo: { ALWAYS_TUNNEL_VIA_PROXY: 2 },
      nsICryptoHash: { SHA256: 3 },
    },
    Cc: {
      '@mozilla.org/network/protocol-proxy-service;1': { getService: () => ({
        newProxyInfoWithAuth: (...args) => ({ args }),
      }) },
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
  giveTheEngine(context);
  vm.createContext(context);
  vm.runInContext(code, context);
  return { proxyInfoForChannel: context.proxyInfoForChannel, Http: context.Ci.nsIHttpChannelInternal };
}

test('SessionRoute.js has the one rule that picks the proxy info of a channel', () => {
  assert.equal(typeof load().proxyInfoForChannel, 'function', 'SessionRoute.js exports proxyInfoForChannel(proxy, channel)');
});

test('the DoH service channel gets the proxy info with the Proxy-Authorization of its proxy', () => {
  const { proxyInfoForChannel, Http } = load();
  assert.equal(typeof proxyInfoForChannel, 'function', 'SessionRoute.js exports proxyInfoForChannel(proxy, channel)');
  const info = proxyInfoForChannel(PROXY, Object.assign(new Http(), { isTRRServiceChannel: true }));
  assert.equal(info.args[AUTHORIZATION], BASIC, 'the DoH request leaves with the preemptive Basic of its proxy');
});

test('a page channel gets the proxy info without the Proxy-Authorization', () => {
  const { proxyInfoForChannel, Http } = load();
  assert.equal(typeof proxyInfoForChannel, 'function', 'SessionRoute.js exports proxyInfoForChannel(proxy, channel)');
  const info = proxyInfoForChannel(PROXY, Object.assign(new Http(), { isTRRServiceChannel: false }));
  assert.equal(info.args[AUTHORIZATION], '', 'a page request answers the 407 with the scheme the proxy offers, as the retail does');
});

test('a channel that is no nsIHttpChannelInternal gets the proxy info of a page', () => {
  const { proxyInfoForChannel } = load();
  assert.equal(typeof proxyInfoForChannel, 'function', 'SessionRoute.js exports proxyInfoForChannel(proxy, channel)');
  assert.equal(proxyInfoForChannel(PROXY, { isTRRServiceChannel: true }).args[AUTHORIZATION], '');
});

test('the browser filter asks that rule, and nothing else in juggler/ reads isTRRServiceChannel', () => {
  assert.match(read('juggler/NetworkObserver.js'), /proxyInfoForChannel\(proxy, channel\)/);
  assert.doesNotMatch(read('juggler/NetworkObserver.js'), /isTRRServiceChannel/);
});
