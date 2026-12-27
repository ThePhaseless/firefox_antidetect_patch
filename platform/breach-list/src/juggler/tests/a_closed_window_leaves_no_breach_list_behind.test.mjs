// RULE: a window that closes leaves no copy of the list of breaches in the parent process.
//
// Mozilla's trust panel makes a BreachAlertsData for each browser window, and its first question put a listener that nobody takes away on the Remote Settings client of the collection, one for the
// browser: the listener kept the instance and its copy of the list, 0.4 MB for each window ever closed, and here a page is a window (about:memory of 120 pages opened and closed on Linux: the
// parent grew by 404 KB for each). The last line of Mozilla's module hands the class to juggler/StealthBreachList.sys.mjs, and one instance answers for all.
//
// This test runs Mozilla's real module, its last line and our module included, on a stand-in for the Remote Settings client.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import v8 from 'node:v8';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8').replace(/\r\n/g, '\n');
// Read where it is needed: a tree of the series from before the hook does not hold this file of Mozilla's, and the test then says so.
const MODULE = 'toolkit/components/passwordmgr/BreachAlertsData.sys.mjs';
const MOZILLA = fs.existsSync(path.join(TREE, MODULE)) ? read(MODULE) : '';
const TAG = 'STEALTH-HOOK(platform/breach-list)';
v8.setFlagsFromString('--expose-gc');
const gc = vm.runInNewContext('gc');

function browser(module = MOZILLA) {
  assert.ok(module, MODULE + ' is not among the files the series changes: nothing of ours shares the list');
  const client = {listeners: [], reads: 0, on(event, listener) { this.listeners.push(listener); },
    async get() { this.reads++; return [{Name: 'Example', Domain: 'example.test'}]; }};
  const scope = {
    WeakRef, Services: {eTLD: {hasRootDomain: (site, domain) => site.endsWith(domain)}},
    ChromeUtils: {
      defineESModuleGetters(lazy, map) { for (const name in map) lazy[name] = name === 'RemoteSettings' ? () => client : {UnknownCollectionError: class {}}; },
      defineLazyGetter(lazy, name) { lazy[name] = {debug() {}, warn() {}, error() {}}; },
      importESModule: url => {
        assert.equal(url, 'resource://gre/modules/juggler/StealthBreachList.sys.mjs');
        return vm.runInContext(read('juggler/StealthBreachList.sys.mjs').replace(/^export /gm, '') + '\n;({stealthShareBreachList})', scope);
      },
    },
  };
  vm.createContext(scope);
  vm.runInContext(module.replace(/^export class (\w+)/m, 'globalThis.$1 = class $1'), scope);
  return {client, BreachAlertsData: scope.BreachAlertsData};
}

async function windowsThatClosed(BreachAlertsData, count) {
  const gone = [];
  for (let i = 0; i < count; i++) {
    let panel = new BreachAlertsData();
    assert.equal((await panel.getAllBreaches()).length, 1);
    gone.push(new WeakRef(panel));
    panel = null;
  }
  for (let i = 0; i < 3; i++) {
    await new Promise(resolve => setTimeout(resolve));
    gc();
  }
  return gone.filter(ref => ref.deref()).length;
}

test('twenty windows that closed left one listener, one reading of the list and no instance', async () => {
  const {client, BreachAlertsData} = browser();
  assert.equal(await windowsThatClosed(BreachAlertsData, 20), 0);
  assert.equal(client.listeners.length, 1);
  assert.equal(client.reads, 1);
});

test('negative control: Mozilla\'s module without the last line keeps every one of them', async () => {
  const {client, BreachAlertsData} = browser(MOZILLA.split('\n').filter(line => !line.includes(TAG)).join('\n'));
  assert.equal(await windowsThatClosed(BreachAlertsData, 20), 20);
  assert.equal(client.listeners.length, 20);
});

test('a window still learns what a sync brought, by the question and by the callback', async () => {
  const {client, BreachAlertsData} = browser();
  const panel = new BreachAlertsData(), logins = new BreachAlertsData(), heard = [];
  await panel.getAllBreaches();
  await logins.subscribe(breaches => heard.push(breaches.length));
  const current = [{Name: 'A', Domain: 'a.test'}, {Name: 'B', Domain: 'b.test'}];
  for (const listener of client.listeners)
    listener({data: {current}});
  assert.equal(await panel.getAllBreaches(), current);
  assert.equal((await panel.getBreachForSite('www.b.test')).Name, 'B');
  assert.deepEqual(heard, [2]);
});

test('the class is handed over by the last line of the module, the only line of ours in it, and our module is packaged', () => {
  assert.equal(MOZILLA.replace(/\s+$/, '').split('\n').pop(),
      'ChromeUtils.importESModule("resource://gre/modules/juggler/StealthBreachList.sys.mjs").stealthShareBreachList(BreachAlertsData);  // ' + TAG);
  assert.equal(MOZILLA.split(TAG).length - 1, 1);
  assert.match(read('juggler/moz.build'), /\n    "StealthBreachList\.sys\.mjs",\n/);
});
