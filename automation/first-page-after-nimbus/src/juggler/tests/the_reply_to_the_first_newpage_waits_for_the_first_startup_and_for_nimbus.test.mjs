// Browser.newPage answers the way the first page of a retail Firefox loads: the window is made after FirstStartup.init has
// ended (first launch of a profile only), in a task of its own, and the reply comes after ExperimentManager.onStartup has
// restored the prefs of Nimbus.
// The real BrowserHandler.js and the real StealthFirstPage.sys.mjs run here (vm, `export ` stripped, as the other tests of
// this folder load them) on fakes of the engine: ChromeUtils, Services.tm (a queue of main-thread tasks that a test runs
// one at a time), the registry that opens the window, FirstStartup and AppConstants. The two anchors of Mozilla's files
// are the calls the test makes by hand; that Mozilla's modules make them is shown by
// the_end_of_first_startup_is_told_to_juggler_when_init_returns.test.mjs and
// the_end_of_onstartup_is_told_to_juggler_whether_it_succeeded_or_failed.test.mjs, which run those modules.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = file => fs.readFileSync(path.join(ROOT, file), 'utf8');
const URL_FIRST_PAGE = 'resource://gre/modules/juggler/StealthFirstPage.sys.mjs';

function load(source, scope, names) {
  vm.createContext(scope);
  vm.runInContext(source.replace(/^export /gm, '') + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

// toolkit/modules/FirstStartup.sys.mjs: the states are numbers and `state` is the getter of `_state`.
const STATE = { NOT_STARTED: 0, IN_PROGRESS: 1, TIMED_OUT: 2, SUCCESS: 3, UNSUPPORTED: 4 };

// One browser: a fresh copy of the module (its two promises are made at load), the BrowserHandler that imports it, and the
// fakes. `handlerSource` lets a negative control run a BrowserHandler without the two awaits.
function browser({ state = STATE.SUCCESS, normandy = true, handlerSource = read('protocol/BrowserHandler.js') } = {}) {
  const tasks = [];       // Services.tm.dispatchToMainThread: runs nothing until the test runs it
  const events = [];      // what happened, in order
  const firstStartup = { ...STATE, state };
  const modules = {
    'resource://gre/modules/FirstStartup.sys.mjs': { FirstStartup: firstStartup },
    'resource://gre/modules/AppConstants.sys.mjs': { AppConstants: { MOZ_NORMANDY: normandy } },
  };
  const engine = {
    ChromeUtils: { importESModule: url => modules[url] || {} },
    Services: { tm: { dispatchToMainThread: task => { tasks.push(task); } } },
  };
  const page = load(read('StealthFirstPage.sys.mjs'), { ...engine },
    ['stealthFirstStartupEnded', 'stealthExperimentManagerStarted', 'stealthBeforeFirstWindow', 'stealthAfterWindow']);
  modules[URL_FIRST_PAGE] = page;

  const { BrowserHandler } = load(handlerSource, {
    ChromeUtils: { importESModule: url => modules[url] || new Proxy(function () {}, { get: () => class {} }) },
    Components: { classes: {}, interfaces: {}, utils: {}, results: {} },
    dump: () => {},
  }, ['BrowserHandler']);
  const registry = {
    newPage: async ({ browserContextId }) => { events.push('window created in ' + browserContextId); return 'target-1'; },
  };
  const handler = Object.create(BrowserHandler.prototype);
  handler._targetRegistry = registry;

  // The reply of Browser.newPage, and whether it has come.
  const asked = { reply: null, replied: false };
  return {
    page, tasks, events, firstStartup,
    newPage() {
      asked.reply = handler['Browser.newPage']({ browserContextId: 'ctx' }).then(value => { asked.replied = true; return value; });
      return asked.reply;
    },
    get replied() { return asked.replied; },
    get reply() { return asked.reply; },
    // One main-thread task, as the event loop runs it.
    runTask() { const task = tasks.shift(); assert.ok(task, 'no task is queued'); task(); },
  };
}

// Every promise that can settle without a new event has settled.
const settle = () => new Promise(resolve => setImmediate(resolve));

test('the reply does not come before ExperimentManager.onStartup has ended and comes after it', async () => {
  const b = browser();
  b.newPage();
  await settle();
  assert.deepEqual(b.events, ['window created in ctx'], 'the window is created at once when no first startup runs');
  assert.equal(b.replied, false, 'the reply came before Nimbus restored its prefs');
  b.page.stealthExperimentManagerStarted();
  const reply = await b.reply;
  assert.equal(reply.targetId, 'target-1');
  assert.equal(b.replied, true);
});

test('negative control: a BrowserHandler without the wait after the window replies before the anchor', async () => {
  const source = read('protocol/BrowserHandler.js').replace(/^\s*await stealthAfterWindow\(\);\n/m, '');
  assert.doesNotMatch(source, /await stealthAfterWindow/, 'the control did not remove the wait');
  const b = browser({ handlerSource: source });
  b.newPage();
  await settle();
  assert.equal(b.replied, true, 'the control must reply at once, or the test above proves nothing');
});

test('on the first launch no window is created before FirstStartup.init has ended, and then only in a later main-thread task', async () => {
  const b = browser({ state: STATE.IN_PROGRESS });
  b.newPage();
  await settle();
  assert.deepEqual(b.events, [], 'a window was created while FirstStartup was running');
  assert.equal(b.tasks.length, 0, 'a task was queued before init ended');

  b.page.stealthFirstStartupEnded(STATE.SUCCESS);
  await settle();
  assert.deepEqual(b.events, [], 'the window was created inside the continuation that init\'s end wakes');
  assert.equal(b.tasks.length, 1, 'init ended and no main-thread task was queued');

  b.runTask();
  await settle();
  assert.deepEqual(b.events, ['window created in ctx'], 'the window was not created by the task');
  assert.equal(b.replied, false, 'the reply came before Nimbus restored its prefs');
  b.page.stealthExperimentManagerStarted();
  assert.equal((await b.reply).targetId, 'target-1');
});

test('negative control: a BrowserHandler without the wait before the window creates it while FirstStartup runs', async () => {
  const source = read('protocol/BrowserHandler.js').replace(/^\s*await stealthBeforeFirstWindow\(\);\n/m, '');
  assert.doesNotMatch(source, /await stealthBeforeFirstWindow/, 'the control did not remove the wait');
  const b = browser({ state: STATE.IN_PROGRESS, handlerSource: source });
  b.newPage();
  await settle();
  assert.deepEqual(b.events, ['window created in ctx'], 'the control must create the window at once, or the test above proves nothing');
});

test('a first startup that timed out still holds the window until init has returned, and no task is queued before that', async () => {
  // FirstStartup.init sets TIMED_OUT inside its spin and returns right after: while the spin runs the state read by
  // Juggler is IN_PROGRESS, so the command waits for the anchor and not for the state.
  const b = browser({ state: STATE.IN_PROGRESS });
  b.newPage();
  await settle();
  b.firstStartup.state = STATE.TIMED_OUT;
  await settle();
  assert.deepEqual(b.events, [], 'a window was created before the anchor ran');
  b.page.stealthFirstStartupEnded(STATE.TIMED_OUT);
  await settle();
  b.runTask();
  b.page.stealthExperimentManagerStarted();
  assert.equal((await b.reply).targetId, 'target-1');
  assert.deepEqual(b.events, ['window created in ctx']);
});

for (const name of ['NOT_STARTED', 'SUCCESS', 'TIMED_OUT', 'UNSUPPORTED']) {
  test(`with FirstStartup in state ${name} there is no wait before the window, and no task is queued`, async () => {
    const b = browser({ state: STATE[name] });
    await b.page.stealthBeforeFirstWindow();
    assert.equal(b.tasks.length, 0, 'a task was queued');
    b.newPage();
    await settle();
    assert.deepEqual(b.events, ['window created in ctx'], 'the window waited for an anchor that no first startup will call');
    assert.equal(b.tasks.length, 0);
    b.page.stealthExperimentManagerStarted();
    assert.equal((await b.reply).targetId, 'target-1');
  });
}

test('negative control: with IN_PROGRESS the same call waits and queues nothing until init has ended', async () => {
  const b = browser({ state: STATE.IN_PROGRESS });
  let done = false;
  b.page.stealthBeforeFirstWindow().then(() => { done = true; });
  await settle();
  assert.equal(done, false);
  assert.equal(b.tasks.length, 0);
});

test('in a build without Normandy the reply does not wait for an anchor', async () => {
  const b = browser({ normandy: false });
  await b.page.stealthAfterWindow();
  b.newPage();
  const reply = await Promise.race([b.reply, settle().then(() => settle()).then(() => 'hang')]);
  assert.notEqual(reply, 'hang', 'Browser.newPage waits for an anchor that a build without Normandy never calls');
  assert.equal(reply.targetId, 'target-1');
});

test('negative control: with Normandy the same call waits', async () => {
  const b = browser({ normandy: true });
  const answer = await Promise.race([b.page.stealthAfterWindow().then(() => 'done'), settle().then(() => settle()).then(() => 'hang')]);
  assert.equal(answer, 'hang');
});

test('an anchor that ran before Juggler asked is not lost', async () => {
  const b = browser({ state: STATE.IN_PROGRESS });
  b.page.stealthFirstStartupEnded(STATE.SUCCESS);
  b.page.stealthExperimentManagerStarted();
  b.newPage();
  await settle();
  assert.deepEqual(b.events, [], 'the window was created before its own main-thread task');
  assert.equal(b.tasks.length, 1);
  b.runTask();
  assert.equal((await b.reply).targetId, 'target-1', 'the reply hangs on an anchor that had already run');
  assert.deepEqual(b.events, ['window created in ctx']);
});

test('negative control: the same asks with no anchor before them stay waiting', async () => {
  const b = browser({ state: STATE.IN_PROGRESS });
  b.newPage();
  await settle();
  assert.equal(b.tasks.length, 0);
  assert.equal(b.replied, false);
});

test('an anchor called twice, or with nobody asking, changes nothing', async () => {
  const b = browser();
  b.page.stealthExperimentManagerStarted();
  b.page.stealthExperimentManagerStarted();
  b.page.stealthFirstStartupEnded(STATE.SUCCESS);
  b.page.stealthFirstStartupEnded(STATE.SUCCESS);
  assert.equal(b.tasks.length, 0, 'an anchor queued a task');
  assert.deepEqual(b.events, []);
});

test('the module does nothing at load: no import, no service, no task, so a background task or xpcshell run is untouched', () => {
  const touched = [];
  const refuse = name => new Proxy({}, { get: (_, key) => { touched.push(name + '.' + String(key)); throw new Error(name + ' used at load'); } });
  const page = load(read('StealthFirstPage.sys.mjs'), {
    ChromeUtils: refuse('ChromeUtils'), Services: refuse('Services'), Components: refuse('Components'),
  }, ['stealthFirstStartupEnded', 'stealthExperimentManagerStarted']);
  // An anchor of Mozilla's only resolves a promise.
  page.stealthFirstStartupEnded(STATE.SUCCESS);
  page.stealthExperimentManagerStarted();
  assert.deepEqual(touched, []);
});
