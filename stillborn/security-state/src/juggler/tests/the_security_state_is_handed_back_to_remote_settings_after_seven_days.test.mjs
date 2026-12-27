// The security state the core puts in the profile ages, and cert_storage trusts
// the CRLite filters for ten days. StealthSecurityState owns the sync of the
// three collections while the data are fresh and gives it back to Remote
// Settings after seven days: the bundle of the intermediates first, then
// RemoteSecuritySettings.init(), once. The real module runs here on stubs, with a
// clock of the test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(ROOT, rel), 'utf8');
const MODULE = 'security/manager/ssl/stealth/StealthSecurityState.sys.mjs';

const DAY = 24 * 60 * 60;
const GENERATED = 1_700_000_000;
const PREF = 'zoom.stealth.securitystate.generated_at';
const START = 'remote-settings:changes-poll-start';
const END = 'remote-settings:changes-poll-end';
const turns = () => new Promise(resolve => setImmediate(resolve));

// One browser. `bundle` is what cacheAll() of the intermediates resolves to (a
// function, or a value); `hasData` whether the attachments cache has something.
async function browser({ generatedAt, age = 0, bundle = true, hasData = false, generate = false }) {
  const calls = [];       // 'cacheAll' and 'init', in order
  const clients = [];     // [collection, options]
  const observers = new Map();
  const clock = { now: (GENERATED + age) * 1000 };
  const world = { bundle, hasData };

  globalThis.Date.now = () => clock.now;
  globalThis.Ci = {};
  globalThis.Cc = {};
  globalThis.Services = {
    prefs: {
      getIntPref: (name, fallback) => (name === PREF && generatedAt !== undefined ? generatedAt : fallback),
      getBoolPref: (name, fallback) => (generate && name.endsWith('.generate') ? true : fallback),
    },
    obs: {
      addObserver(observer, topic) {
        observers.set(topic, [...(observers.get(topic) || []), observer]);
      },
    },
  };
  let state;
  const modules = {
    RemoteSettings: (collection, options) => {
      clients.push([collection, options]);
      return {
        attachments: {
          cacheAll: async () => {
            calls.push('cacheAll');
            return typeof world.bundle === 'function' ? world.bundle() : world.bundle;
          },
          cacheImpl: { hasData: async () => world.hasData },
        },
      };
    },
    // init() of Mozilla asks ownsSync() first, through the hook.
    RemoteSecuritySettings: { init: () => calls.push(state.ownsSync() ? 'init refused' : 'init') },
  };
  globalThis.ChromeUtils = {
    generateQI: () => () => {},
    now: () => 0,
    defineESModuleGetters(target, map) {
      for (const name of Object.keys(map)) {
        Object.defineProperty(target, name, { get: () => modules[name] });
      }
    },
  };
  // An engine with no module never hands the sync back: a failure, not an import error.
  assert.ok(fs.existsSync(path.join(ROOT, MODULE)), `the engine has no ${MODULE}: nothing hands the sync of the security state back`);
  browser.count = (browser.count || 0) + 1;
  const url = new URL(`../../${MODULE}?${browser.count}`, import.meta.url);
  state = (await import(url.href)).StealthSecurityState;
  const notify = async topic => {
    for (const observer of observers.get(topic) || []) {
      observer(null, topic, '');
    }
    await turns();
  };
  return { state, calls, clients, clock, world, notify, observers };
}

async function startAndPoll(b) {
  const owns = b.state.ownsSync();
  await turns();
  await b.notify(START);
  await b.notify(END);
  return owns;
}

test('without the pref the module keeps the sync, whatever the age', async () => {
  const b = await browser({ age: 30 * DAY });
  assert.equal(await startAndPoll(b), true);
  assert.equal(b.state.ownsSync(), true);
  assert.deepEqual(b.calls, []);
  assert.equal(b.observers.size, 0);
});

test('a core that put nothing gives the sync to Mozilla at once', async () => {
  const b = await browser({ generatedAt: 0 });
  assert.equal(await startAndPoll(b), false);
  assert.deepEqual(b.calls, []);
});

test('six days old: the sync stays and nothing is asked', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 6 * DAY });
  assert.equal(await startAndPoll(b), true);
  assert.equal(b.state.ownsSync(), true);
  assert.deepEqual(b.calls, []);
  assert.deepEqual(b.clients, []);
});

test('one second before the seventh day: the sync stays and nothing is asked', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 7 * DAY - 1 });
  assert.equal(await startAndPoll(b), true);
  assert.equal(b.state.ownsSync(), true);
  assert.deepEqual(b.calls, []);
  assert.deepEqual(b.clients, []);
});

for (const [name, age] of [['on the seventh day', 7 * DAY], ['one second after the seventh day', 7 * DAY + 1]]) {
  test(`${name}: the bundle, then init()`, async () => {
    const b = await browser({ generatedAt: GENERATED, age });
    await startAndPoll(b);
    assert.deepEqual(b.calls, ['cacheAll', 'init']);
    assert.equal(b.state.ownsSync(), false);
  });
}

test('eight days old: the bundle, then init(), once', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 8 * DAY });
  await startAndPoll(b);
  await startAndPoll(b);
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
  assert.equal(b.state.ownsSync(), false);
});

test('the age is read at each poll: a session that crosses the seventh day', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 6 * DAY });
  await startAndPoll(b);
  b.clock.now += 2 * DAY * 1000;
  await b.notify(START);
  assert.deepEqual(b.calls, ['cacheAll'], 'init() waits for the end of the running poll');
  await b.notify(END);
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
});

test('a poll whose request fails ends with no notification: init() waits for the next one', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 6 * DAY });
  await startAndPoll(b);
  b.clock.now += 2 * DAY * 1000;
  await b.notify(START);
  assert.deepEqual(b.calls, ['cacheAll']);
  b.clock.now += DAY * 1000;
  await b.notify(START);
  assert.deepEqual(b.calls, ['cacheAll']);
  await b.notify(END);
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
});

test('a poll with a failed collection ends with sync-error', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 6 * DAY });
  await startAndPoll(b);
  b.clock.now += 2 * DAY * 1000;
  await b.notify(START);
  await b.notify('remote-settings:sync-error');
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
});

test('pollChanges() notifies sync-error once a round, and nothing when its request fails', () => {
  const source = read('services/settings/remote-settings.sys.mjs');
  assert.equal(source.split('"remote-settings:sync-error"').length, 2);
  const loop = source.indexOf('for (const change of changes)');
  assert.ok(loop > 0 && source.indexOf('"remote-settings:sync-error"') > source.indexOf('// Polling is done.', loop));
  const failed = source.slice(source.indexOf('pollResult = await lazy.Utils.fetchLatestChanges'), source.indexOf('Polling for changes failed'));
  assert.ok(failed.length > 0);
  assert.equal(failed.includes('notifyObservers'), false);
});

test('init() comes only after the bundle has ended, and after the poll', async () => {
  let finish;
  const b = await browser({ generatedAt: GENERATED, age: 6 * DAY, bundle: () => new Promise(resolve => (finish = resolve)) });
  await startAndPoll(b);
  b.clock.now += 2 * DAY * 1000;
  await b.notify(START);
  await b.notify(END);
  assert.deepEqual(b.calls, ['cacheAll']);
  assert.equal(b.state.ownsSync(), true);
  finish(true);
  await turns();
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
});

for (const [name, failure] of [['false', false], ['offline', null], ['a throw', () => Promise.reject(new Error('down'))]]) {
  test(`a bundle that fails (${name}) keeps the sync and is tried at the next poll`, async () => {
    const b = await browser({ generatedAt: GENERATED, age: 8 * DAY, bundle: failure });
    await startAndPoll(b);
    assert.equal(b.state.ownsSync(), true);
    assert.equal(b.calls.includes('init'), false);
    b.world.bundle = true;
    await startAndPoll(b);
    assert.equal(b.calls.at(-1), 'init');
    assert.equal(b.calls.filter(call => call === 'init').length, 1);
  });
}

test('a cache that already has the bundle is a bundle', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 8 * DAY, bundle: null, hasData: true });
  await startAndPoll(b);
  assert.deepEqual(b.calls, ['cacheAll', 'init']);
});

test('a generation keeps the sync', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 30 * DAY, generate: true });
  assert.equal(await startAndPoll(b), true);
  assert.deepEqual(b.calls, []);
});

test('the client is the one the constructor of IntermediatePreloads asks for', async () => {
  const b = await browser({ generatedAt: GENERATED, age: 8 * DAY });
  await startAndPoll(b);
  const mozilla = read('security/manager/ssl/RemoteSecuritySettings.sys.mjs');
  const constant = name => mozilla.match(new RegExp(`const ${name} = "([^"]+)"`))[1];
  assert.deepEqual(b.clients[0], ['intermediates', {
    bucketName: constant('SECURITY_STATE_BUCKET'),
    signerName: constant('SECURITY_STATE_SIGNER'),
    localFields: ['cert_import_complete'],
  }]);
  assert.match(mozilla, /RemoteSettings\("intermediates", \{[\s\S]{0,200}localFields: \["cert_import_complete"\],/);
});
