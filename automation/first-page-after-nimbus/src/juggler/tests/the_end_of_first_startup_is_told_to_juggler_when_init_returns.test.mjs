// The anchor in Mozilla's toolkit/modules/FirstStartup.sys.mjs, shown by running Mozilla's module: FirstStartup.init
// runs here as Mozilla wrote it (vm, `export ` stripped, the static imports turned into the ChromeUtils.importESModule
// of the fakes) on fakes of the engine, and the fake StealthFirstPage.sys.mjs records what it is told and when.
//
// - init(true) with Normandy finishing: the end is told once, with SUCCESS, after the spin of the event loop has ended.
// - init(true) with Normandy never finishing and a timeout of 0: the end is told once, with TIMED_OUT.
// - init(true) with nothing to wait for (no Normandy): the end is told once, with UNSUPPORTED.
// - init(false) (a profile that existed): nothing is told, the state stays NOT_STARTED, and Juggler waits for nothing.
// - Negative control: the same module without the line of the anchor tells nothing.
//
// The spin is a loop that asks its condition and, between two asks, lets the microtasks of the module run (a fake of
// Services.tm.spinEventLoopUntil: the engine runs the event loop there).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const FILE = 'toolkit/modules/FirstStartup.sys.mjs';
const TAG = 'STEALTH-HOOK(automation/first-page-after-nimbus)';
const URL_OURS = 'resource://gre/modules/juggler/StealthFirstPage.sys.mjs';
const STATE = { NOT_STARTED: 0, IN_PROGRESS: 1, TIMED_OUT: 2, SUCCESS: 3, UNSUPPORTED: 4 };

// Any property is a function that does nothing and has any property: Glean.firstStartup.elapsed.set(...), GleanPings.x.submit().
const anything = () => new Proxy(function () {}, { get: () => anything(), apply: () => undefined });

// Mozilla's module, as the engine would evaluate it: `export ` removed, `import { X } from "url"` as an importESModule.
// `normandyInit` is 'resolved' or 'never': what Normandy.init() gives, a promise made in the module's own context, so that
// its microtasks are the ones the spin lets run.
function firstStartup({ normandy = true, timeout = 30000, normandyInit, withoutHook = false }) {
  let text = fs.readFileSync(path.join(TREE, FILE), 'utf8');
  if (withoutHook) text = text.split('\n').filter(line => !line.includes(TAG)).join('\n');
  text = text.replace(/^export /gm, '').replace(/^import \{ (\w+) \} from "([^"]+)";$/gm, 'const { $1 } = ChromeUtils.importESModule("$2");');

  let context;
  const events = [];
  const told = [];
  const modules = {
    'resource://gre/modules/AppConstants.sys.mjs': { AppConstants: { MOZ_NORMANDY: normandy, MOZ_UPDATE_AGENT: false } },
    [URL_OURS]: { stealthFirstStartupEnded: state => { events.push('told'); told.push(state); } },
  };
  // The modules Mozilla's file asks for lazily (ChromeUtils.defineESModuleGetters).
  const lazyModules = {
    BrowserUtils: {},
    ExperimentAPI: { getAndClearFirstStartupTimestamps: () => null },
    Normandy: { init: () => vm.runInContext(normandyInit === 'resolved' ? 'Promise.resolve()' : 'new Promise(() => {})', context) },
    TaskScheduler: { deleteAllTasks: async () => {} },
  };
  const scope = {
    ChromeUtils: {
      importESModule: url => { assert.ok(modules[url], 'an import nobody faked: ' + url); return modules[url]; },
      defineESModuleGetters: (target, map) => {
        for (const name of Object.keys(map)) Object.defineProperty(target, name, { get: () => lazyModules[name] });
      },
      now: () => 0,
    },
    Services: {
      prefs: {
        getIntPref: (name, fallback) => (name === 'first-startup.timeout' ? timeout : fallback),
        getBoolPref: (name, fallback) => fallback,
      },
      tm: {
        // The engine runs its event loop here until the condition is true; the microtasks of the module are the events.
        spinEventLoopUntil: (reason, condition) => {
          for (let turn = 0; turn < 100; turn++) {
            if (condition()) { events.push('spin ended'); return; }
            drain();
          }
          assert.fail('the spin never ended');
        },
      },
    },
    Glean: anything(),
    GleanPings: anything(),
  };
  context = vm.createContext(scope, { microtaskMode: 'afterEvaluate' });
  const drain = () => vm.runInContext('0', context);
  vm.runInContext(text + '\n;globalThis.__FirstStartup = FirstStartup;', context, { filename: FILE });
  return { FirstStartup: scope.__FirstStartup, events, told };
}

test('init with Normandy done tells the end once, with SUCCESS, after the spin has ended', () => {
  const { FirstStartup, events, told } = firstStartup({ normandyInit: 'resolved' });
  FirstStartup.init(true);
  assert.equal(FirstStartup.state, STATE.SUCCESS);
  assert.deepEqual(told, [STATE.SUCCESS]);
  assert.deepEqual(events, ['spin ended', 'told'], 'the end was told before the spin ended, or not once');
});

test('init that timed out tells the end once, with TIMED_OUT, while Normandy has not finished', () => {
  const { FirstStartup, events, told } = firstStartup({ timeout: 0, normandyInit: 'never' });
  FirstStartup.init(true);
  assert.equal(FirstStartup.state, STATE.TIMED_OUT);
  assert.deepEqual(told, [STATE.TIMED_OUT]);
  assert.deepEqual(events, ['spin ended', 'told']);
});

test('init with nothing to wait for tells the end once, with UNSUPPORTED', () => {
  const { FirstStartup, events, told } = firstStartup({ normandy: false, normandyInit: 'never' });
  FirstStartup.init(true);
  assert.equal(FirstStartup.state, STATE.UNSUPPORTED);
  assert.deepEqual(told, [STATE.UNSUPPORTED]);
  assert.deepEqual(events, ['told'], 'there is no spin when there is nothing to wait for');
});

test('init of a profile that existed tells nothing and leaves the state NOT_STARTED, so Juggler waits for nothing', () => {
  const { FirstStartup, events, told } = firstStartup({ normandyInit: 'never' });
  FirstStartup.init(false);
  assert.equal(FirstStartup.state, STATE.NOT_STARTED);
  assert.deepEqual(told, []);
  assert.deepEqual(events, []);
});

test('negative control: the module without the line of the anchor tells nothing, in every case above', () => {
  for (const options of [{ normandyInit: 'resolved' }, { timeout: 0, normandyInit: 'never' }, { normandy: false, normandyInit: 'never' }]) {
    const { FirstStartup, events, told } = firstStartup({ ...options, withoutHook: true });
    FirstStartup.init(true);
    assert.deepEqual(told, []);
    assert.ok(!events.includes('told'));
    assert.notEqual(FirstStartup.state, STATE.IN_PROGRESS, 'init did not run to its end, so the control proves nothing');
  }
});
