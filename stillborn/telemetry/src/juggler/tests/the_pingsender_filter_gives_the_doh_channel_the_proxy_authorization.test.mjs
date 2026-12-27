// The filter of the pingsender task gives the DoH service channel the proxy info built for the DoH server, a page channel the one built
// for a page: the same rule as the browser's filter (SessionRoute.proxyInfoForChannel).
//
// Behind an http or https proxy with credentials, the request for the DoH server carries a preemptive Proxy-Authorization (Basic) on its
// proxy info, and a page request carries none (proxyAuthorizationHeaderFor). The task used to build ONE proxy info, the page one, and to
// hand it to every channel, the DoH channel of the resolver included: the proxy answered 407 to the DoH request, the resolver went round
// TRR-only (nsHostResolver.cpp) until the core closed the task after its grace, ten seconds at every close of the browser.
//
// This test runs the REAL text of the task, of StealthPingsenderRoute.sys.mjs, of StealthPingsender.sys.mjs, of SessionRoute.js and of
// TrrPrefs.js together, on stubs of the platform only. The credentials are made up for the test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { exitReflexService, giveTheEngine, loadTrrPrefs } from './_exit_reflex.mjs';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');

const OWN_FILE = 'toolkit/components/telemetry/app/StealthPingsender.sys.mjs';
const ROUTE_FILE = 'toolkit/components/telemetry/pings/StealthPingsenderRoute.sys.mjs';
const TASK_FILE = 'toolkit/components/telemetry/pings/BackgroundTask_pingsender.sys.mjs';
const SESSION_ROUTE_FILE = 'juggler/SessionRoute.js';

const URL_OF = {
  'resource://gre/modules/TelemetrySend.sys.mjs': 'telemetrySend',
  'resource://gre/modules/StealthPingsender.sys.mjs': 'pingsender',
  'resource://gre/modules/AppConstants.sys.mjs': 'appConstants',
  'resource://gre/modules/backgroundtasks/StealthPingsenderRoute.sys.mjs': 'route',
};

// The constant of nsIProxyInfo this test stubs, written here with its source: netwerk/base/nsIProxyInfo.idl of Mozilla (tag
// FIREFOX_159_0_RELEASE), `const unsigned short TRANSPARENT_PROXY_RESOLVES_HOST = 1 << 0;`. A file of Mozilla is not in the tree a test of the
// series runs on, so the test carries the number and says where it comes from.
const TRANSPARENT_PROXY_RESOLVES_HOST = 1 << 0;
const FLAGS = 7; // aFlags in newProxyInfoWithAuth

// The text of a module turned into a function body: imports become lookups in `modules`, `export` is dropped, the exported names are
// returned.
function moduleFunction(text, ctx) {
  const names = [...text.matchAll(/^export (?:async )?(?:function|const|let|var) (\w+)/gm)].map(m => m[1]);
  const body = text
    .replace(/^import \* as (\w+) from "([^"]+)";.*$/gm, 'const $1 = __module("$2");')
    .replace(/^import \{([^}]*)\} from "([^"]+)";.*$/gm, 'const {$1} = __module("$2");')
    .replace(/^export \{[^}]*\} from "[^"]+";.*$/gm, '')
    .replace(/^export /gm, '');
  return vm.runInContext(`(function (__module) {\n${body}\nreturn { ${names.join(', ')} };\n})`, ctx);
}

// A browser's worth of stubs, and the modules loaded on them. `service` is what the engine answers (see _exit_reflex.mjs), `missing`
// leaves the exit-reflex service out of the platform.
function world({ env, service, missing = false }) {
  const filters = [];
  const built = [];
  const sent = [];
  const removed = [];
  const globals = {
    Math, TextEncoder, btoa, String, Array, Uint8Array, URL,
    console: { log() {} },
    Cr: {},
    Components: { Exception: class extends Error {} },
    Ci: {
      nsIHttpChannelInternal: class {},
      nsIFile: 'nsIFile',
      nsIProtocolProxyService: 'nsIProtocolProxyService',
      nsIProtocolProxyChannelFilter: 'filter',
      nsIInterfaceRequestor: 'nsIInterfaceRequestor',
      nsIAuthPrompt2: { name: 'nsIAuthPrompt2' },
      nsIProxyInfo: { TRANSPARENT_PROXY_RESOLVES_HOST },
      nsICryptoHash: { SHA256: 3 },
    },
    Cc: {
      '@mozilla.org/security/hash;1': { createInstance: () => ({ init() {}, update() {}, finish: () => '' }) },
      '@mozilla.org/file/local;1': { createInstance: () => ({ initWithPath() {} }) },
      '@mozilla.org/network/protocol-proxy-service;1': {
        getService: () => ({
          registerChannelFilter: (f, p) => filters.push([f, p]),
          newProxyInfoWithAuth: (...args) => { const info = { args }; built.push(info); return info; },
        }),
      },
    },
    ChromeUtils: { generateQI: () => () => null },
    Services: {
      env: { get: () => env ?? '', set() {} },
      prefs: { readUserPrefsFromFile() {} },
    },
    IOUtils: { readUTF8: async () => '{}', remove: async p => { removed.push(p); } },
  };
  const engine = giveTheEngine(globals, { service, missing });
  const ctx = vm.createContext(globals);

  const modules = {};
  const resolve = url => {
    const key = URL_OF[url];
    assert.ok(key && modules[key], `a module the test does not know: ${url}`);
    return modules[key];
  };
  const trrPrefs = loadTrrPrefs();
  const sessionRoute = moduleFunction(read(SESSION_ROUTE_FILE), ctx)(resolve);
  globals.ChromeUtils.importESModule = url => {
    if (/juggler\/SessionRoute\.js$/.test(url))
      return sessionRoute;
    if (/juggler\/TrrPrefs\.js$/.test(url))
      return trrPrefs;
    throw new Error(`a module the test does not know: ${url}`);
  };
  modules.appConstants = { AppConstants: { MOZ_APP_NAME: 'firefox', platform: 'win' } };
  modules.pingsender = moduleFunction(read(OWN_FILE), ctx)(resolve);
  // A ping that reaches the sender is recorded and not sent: the question of this test is whether it gets there.
  modules.telemetrySend = {
    PINGSENDER_ROUTE_ENV: modules.pingsender.PINGSENDER_ROUTE_ENV,
    sendStandalonePing: async (endpoint) => { sent.push(endpoint); },
  };
  modules.route = moduleFunction(read(ROUTE_FILE), ctx)(resolve);
  const task = moduleFunction(read(TASK_FILE), ctx)(resolve);
  return {
    ctx, engine, filters, built, sent, removed, route: modules.route, pingsender: modules.pingsender,
    runTask: endpoint => task.runBackgroundTask({ length: 2, getArgument: i => (i === 0 ? endpoint : '/pings/p1') }),
    // What a ping to `endpoint` would carry from here: the callbacks of the road, if the task took one.
    callbacksFor: endpoint => {
      const request = { channel: {} };
      modules.pingsender.stealthAttachRoute(request, endpoint);
      return request.channel.notificationCallbacks;
    },
  };
}

const ENDPOINT = 'https://incoming.telemetry.mozilla.org/submit/x';
const AUTHORIZATION = 5; // aProxyAuthorizationHeader in newProxyInfoWithAuth

// An http proxy of the session with credentials (made up), its road with it.
const PROXY = {
  type: 'http', host: 'gw', port: 3128, bypass: ['localhost'], username: 'some-user', password: 'some-secret',
  road: { forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' }, exit: { v4: true, v6: null, udp: 'none' } },
};
const ENV = JSON.stringify({ proxy: PROXY, prefs: 'P/prefs.js' });
const BASIC = 'Basic ' + Buffer.from('some-user:some-secret').toString('base64');

// What the filter of the task answers a channel to `host`: `doh` is the DoH service channel of the resolver (an nsIHttpChannelInternal
// whose isTRRServiceChannel is true), otherwise a channel of a page (an nsIHttpChannelInternal whose isTRRServiceChannel is false).
async function answerOf({ host, doh }) {
  const w = world({ env: ENV, service: exitReflexService({ answer: () => false }) });
  await w.runTask(ENDPOINT);
  assert.equal(w.filters.length, 1, 'one channel filter');
  const Http = vm.runInContext('Ci.nsIHttpChannelInternal', w.ctx);
  const channel = Object.assign(new Http(), { URI: { host }, isTRRServiceChannel: doh });
  const answers = [];
  w.filters[0][0].applyFilter(channel, { default: true }, { onProxyFilterResult: info => answers.push(info) });
  assert.equal(answers.length, 1, 'answered once');
  return answers[0];
}

test('the filter of the pingsender task gives the DoH service channel the proxy info with the Proxy-Authorization of its proxy', async () => {
  const info = await answerOf({ host: 'mozilla.cloudflare-dns.com', doh: true });
  assert.ok(info.args, 'the proxy info of the record, not the default one');
  assert.equal(info.args[AUTHORIZATION], BASIC, 'the DoH request leaves with the preemptive Basic of its proxy');
});

test('the filter of the pingsender task gives a page channel the proxy info without the Proxy-Authorization', async () => {
  const info = await answerOf({ host: 'incoming.telemetry.mozilla.org', doh: false });
  assert.ok(info.args, 'the proxy info of the record, not the default one');
  assert.equal(info.args[AUTHORIZATION], '', 'a ping answers the 407 with the scheme the proxy offers, as the retail does');
});

test('the filter of the pingsender task keeps the bypass: a bypassed host, DoH channel or not, gets the default proxy info', async () => {
  for (const doh of [true, false])
    assert.deepEqual(await answerOf({ host: 'localhost', doh }), { default: true }, `doh=${doh}`);
});

test('the task and the browser ask one rule: only SessionRoute.js reads isTRRServiceChannel', () => {
  for (const file of [ROUTE_FILE, 'juggler/NetworkObserver.js'])
    assert.doesNotMatch(read(file), /isTRRServiceChannel/, file);
  assert.match(read(ROUTE_FILE), /proxyInfoForChannel\(proxy, channel\)/);
});
