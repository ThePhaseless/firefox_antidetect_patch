// A pingsender task whose proxy info cannot be built sends nothing, and never leaves DIRECT.
//
// The background task of the shutdown pings (BackgroundTask_pingsender.sys.mjs) takes the road of the session from its environment
// (StealthPingsenderRoute.takeSessionRoute) and registers a channel filter that answers the ping with the proxy info of the session's
// proxy record. For a SOCKS record that proxy info is built by asking the engine (nsIJugglerExitReflex.nameGoesToTheProxy,
// SessionRoute.js newProxyInfoFor). If the filter built it per channel and the engine could not answer (the service missing, or
// throwing), the filter would throw: necko skips a filter that throws, and the ping would leave with no proxy at all.
// So the two proxy infos of the record (the one of a page and the one of the DoH service channel: SessionRoute.proxyInfoForChannel
// picks between them) are built ONCE in takeSessionRoute, before the filter is registered: a throw refuses the task (no filter, no
// callbacks, no ping sent), and the filter only answers with those objects, or with the default proxy info for a bypassed host.
//
// This test runs the REAL text of the task, of StealthPingsenderRoute.sys.mjs, of StealthPingsender.sys.mjs, of SessionRoute.js
// (newProxyInfoFor, proxyForHost, proxyAuthCallbacks) and of TrrPrefs.js (roadEntry) together, on stubs of the platform only: the
// environment, the prefs, the protocol proxy service, Cc and Ci, the exit-reflex service (_exit_reflex.mjs) and the sender of a ping.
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

// The constants of nsIProxyInfo, read from the IDL itself: the test follows the number Mozilla gives, not a copy of it.
const idl = read('netwerk/base/nsIProxyInfo.idl');
function constant(name) {
  const m = idl.match(new RegExp(`const\\s+unsigned\\s+(?:short|long)\\s+${name}\\s*=\\s*([^;]+);`));
  assert.ok(m, `${name} is declared in nsIProxyInfo.idl`);
  const shift = m[1].trim().match(/^1\s*<<\s*(\d+)$/);
  return shift ? 1 << Number(shift[1]) : Number(m[1].trim());
}
const TRANSPARENT_PROXY_RESOLVES_HOST = constant('TRANSPARENT_PROXY_RESOLVES_HOST');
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
    },
    Cc: {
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
    engine, filters, built, sent, removed, route: modules.route, pingsender: modules.pingsender,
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

// A SOCKS5 record of the session, its road with it (as the commands carry it).
const PROXY = {
  type: 'socks', host: 'gw', port: 1080, bypass: ['localhost'],
  road: {
    forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
    exit: { v4: true, v6: null, udp: 'none' },
  },
};
const ENV = JSON.stringify({ proxy: PROXY, prefs: 'P/prefs.js' });

// Everything the refused task must leave undone.
function assertNothingWentOut(w) {
  assert.equal(w.filters.length, 0, 'no channel filter was registered');
  assert.equal(w.built.length, 0, 'no proxy info was built');
  assert.equal(w.sent.length, 0, 'no ping reached the sender');
  assert.deepEqual(w.removed, [], 'the ping stays on disk');
  assert.equal(w.callbacksFor(ENDPOINT), undefined, 'no callbacks of the road were taken (useCallbacksFrom was not called)');
  assert.equal(w.route.pingAuthFor('incoming.telemetry.mozilla.org'), null, 'the session proxy was not set');
}

test('the engine throws when asked where the name goes: the task refuses, no filter, no ping', async () => {
  const service = exitReflexService({ answer: () => { throw new Error('NS_ERROR_INVALID_ARG: the engine cannot say'); } });
  const w = world({ env: ENV, service });
  await assert.rejects(w.runTask(ENDPOINT), /the engine cannot say/);
  assert.equal(service.asked.length, 1, 'the engine was asked, by the task, before any filter');
  assertNothingWentOut(w);
});

test('the engine service is missing: the task refuses, no filter, no ping', async () => {
  const w = world({ env: ENV, missing: true });
  await assert.rejects(w.runTask(ENDPOINT), /nsIJugglerExitReflex is not there/);
  assertNothingWentOut(w);
});

for (const answer of [true, false]) {
  test(`the engine answers ${answer}: two proxy infos, built once, answer every governed channel`, async () => {
    const service = exitReflexService({ answer: () => answer });
    const w = world({ env: ENV, service });
    await w.runTask(ENDPOINT);

    assert.equal(w.sent.length, 1, 'the ping reached the sender');
    assert.equal(w.filters.length, 1, 'one channel filter');
    assert.equal(w.filters[0][1], 0, 'at priority 0');
    assert.equal(w.built.length, 2, 'two proxy infos built: the one of a page and the one of the DoH service channel');
    assert.equal(service.asked.length, 2, 'the engine asked once for each');
    assert.deepEqual(service.asked[0], ['socks5,name,address,v4', false], 'for the entry of the record, as a page');
    assert.deepEqual(service.asked[1], ['socks5,name,address,v4', true], 'for the entry of the record, as the DoH server');
    assert.equal(w.built[0].args[FLAGS] & TRANSPARENT_PROXY_RESOLVES_HOST, answer ? TRANSPARENT_PROXY_RESOLVES_HOST : 0,
        'the name flag is the answer of the engine');
    assert.ok(w.callbacksFor(ENDPOINT), 'the callbacks of the road are taken');

    const filter = w.filters[0][0];
    const answers = [];
    const callback = { onProxyFilterResult: info => answers.push(info) };
    const defaultProxyInfo = { defaultProxyInfo: true };
    for (const host of ['incoming.telemetry.mozilla.org', 'incoming.telemetry.mozilla.org', 'example.test'])
      filter.applyFilter({ URI: { host } }, defaultProxyInfo, callback);
    filter.applyFilter({ URI: { host: 'localhost' } }, defaultProxyInfo, callback);

    assert.equal(answers.length, 4);
    assert.equal(answers[0], w.built[0], 'a governed host gets the prebuilt proxy info');
    assert.equal(answers[1], answers[0], 'the same object on every call');
    assert.equal(answers[2], answers[0], 'the same object for another governed host');
    assert.equal(answers[3], defaultProxyInfo, 'a bypassed host gets the default proxy info');
    assert.equal(w.built.length, 2, 'no proxy info built by the filter');
    assert.equal(service.asked.length, 2, 'the engine is not asked per channel');
  });
}
