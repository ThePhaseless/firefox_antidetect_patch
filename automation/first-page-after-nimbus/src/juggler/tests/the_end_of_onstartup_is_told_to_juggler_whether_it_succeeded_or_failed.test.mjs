// The anchor in Mozilla's toolkit/components/nimbus/ExperimentAPI.sys.mjs, shown by running Mozilla's module:
// ExperimentAPI.init() runs the real #init (vm, `export ` stripped, the static imports turned into the
// ChromeUtils.importESModule of the fakes) on fakes of the engine and of Nimbus' lazy modules, and the fake
// StealthFirstPage.sys.mjs records what it is told and when.
//
// - onStartup that resolves: the end is told once, after onStartup has ended and before the loader is enabled.
// - onStartup that is rejected: the end is told all the same, once, and init goes on to enable the loader.
// - Negative control: the same module without the line of the anchor tells nothing.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const FILE = 'toolkit/components/nimbus/ExperimentAPI.sys.mjs';
const TAG = 'STEALTH-HOOK(automation/first-page-after-nimbus)';
const URL_OURS = 'resource://gre/modules/juggler/StealthFirstPage.sys.mjs';

const settle = () => new Promise(resolve => setImmediate(resolve));

// `onStartup` is the fake of ExperimentManager.onStartup: it gets the log of events and returns a promise.
function experimentApi({ onStartup, withoutHook = false }) {
  let text = fs.readFileSync(path.join(TREE, FILE), 'utf8');
  if (withoutHook) text = text.split('\n').filter(line => !line.includes(TAG)).join('\n');
  text = text.replace(/^export /gm, '').replace(/^import \{ (\w+) \} from "([^"]+)";$/gm, 'const { $1 } = ChromeUtils.importESModule("$2");');

  const events = [];
  const errors = [];
  const told = [];
  class ExperimentManager {
    constructor() { this.store = { init: async () => {}, on() {}, off() {} }; }
    onStartup() { return onStartup(events); }
  }
  class RemoteSettingsExperimentLoader {
    async enable() { events.push('loader enabled'); }
    async onEnabledPrefChange() {}
  }
  const modules = {
    'resource://gre/modules/XPCOMUtils.sys.mjs': {
      XPCOMUtils: {
        // Mozilla's table of lazy modules: the fakes it asks for, by the names it gives them.
        declareLazy: spec => {
          for (const name of ['AsyncShutdown', 'ExperimentManager', 'FeatureManifest', 'FirstStartup', 'NimbusMigrations',
            'NimbusTelemetry', 'RemoteSettings', 'RemoteSettingsExperimentLoader', 'UnenrollmentCause', 'log', 'COLLECTION_ID'])
            assert.ok(name in spec, 'the module no longer asks for ' + name + ': the fake is out of date');
          return {
            AsyncShutdown: { appShutdownConfirmed: { addBlocker() {}, removeBlocker() {} } },
            ExperimentManager,
            FeatureManifest: {},
            FirstStartup: { state: 3, IN_PROGRESS: 1 },
            NimbusMigrations: { applyMigrations: async () => {}, Phase: { INIT_STARTED: 1, AFTER_STORE_INITIALIZED: 2, AFTER_REMOTE_SETTINGS_UPDATE: 3 } },
            RemoteSettingsExperimentLoader,
            log: { error: (...args) => errors.push(args[0]) },
          };
        },
      },
    },
    'resource://gre/modules/AppConstants.sys.mjs': { AppConstants: { MOZ_CRASHREPORTER: false, MOZ_APP_NAME: 'firefox' } },
    [URL_OURS]: { stealthExperimentManagerStarted: () => { events.push('told'); told.push(true); } },
  };
  const scope = {
    ChromeUtils: {
      importESModule: url => { assert.ok(modules[url], 'an import nobody faked: ' + url); return modules[url]; },
      now: () => 0,
      defineLazyGetter() {},
    },
    Services: {
      appinfo: { processType: 0, PROCESS_TYPE_DEFAULT: 0 },
      prefs: {
        getBoolPref: (name, fallback) => fallback, getStringPref: () => 'default', addObserver() {}, removeObserver() {},
        prefHasUserValue: () => true,   // the constructor caches the profile id: a profile that has one
      },
      policies: { isAllowed: () => true },
      startup: { isInOrBeyondShutdownPhase: () => false },
      obs: { notifyObservers() {} },
    },
    Ci: { nsIAppStartup: { SHUTDOWN_PHASE_APPSHUTDOWNCONFIRMED: 1 } },
    console,
  };
  vm.createContext(scope);
  vm.runInContext(text + '\n;globalThis.__ExperimentAPI = ExperimentAPI;', scope, { filename: FILE });
  return { ExperimentAPI: scope.__ExperimentAPI, events, errors, told };
}

test('init tells the end of onStartup once, after it has ended and before the loader is enabled', async () => {
  let release;
  const gate = new Promise(resolve => { release = resolve; });
  const { ExperimentAPI, events, told } = experimentApi({
    onStartup: async events => { events.push('onStartup begins'); await gate; events.push('onStartup ended'); },
  });
  const init = ExperimentAPI.init();
  await settle();
  assert.deepEqual(events, ['onStartup begins'], 'the end was told while onStartup was still running');
  assert.deepEqual(told, []);
  release();
  assert.equal(await init, true);
  assert.deepEqual(events, ['onStartup begins', 'onStartup ended', 'told', 'loader enabled']);
  assert.equal(told.length, 1);
});

test('init tells the end of onStartup all the same when onStartup is rejected, and goes on', async () => {
  const { ExperimentAPI, events, errors, told } = experimentApi({
    onStartup: async events => { events.push('onStartup begins'); throw new Error('the store is broken'); },
  });
  assert.equal(await ExperimentAPI.init(), true);
  assert.deepEqual(events, ['onStartup begins', 'told', 'loader enabled']);
  assert.equal(told.length, 1);
  assert.deepEqual(errors, ['Failed to initialize ExperimentManager:'], 'Mozilla logs the failure and does not rethrow');
});

test('negative control: the module without the line of the anchor tells nothing, with onStartup resolved or rejected', async () => {
  for (const onStartup of [async events => { events.push('onStartup ended'); }, async () => { throw new Error('the store is broken'); }]) {
    const { ExperimentAPI, events, told } = experimentApi({ onStartup, withoutHook: true });
    assert.equal(await ExperimentAPI.init(), true);
    assert.deepEqual(told, []);
    assert.ok(events.includes('loader enabled'), 'init did not run to the loader, so the control proves nothing');
    assert.ok(!events.includes('told'));
  }
});
