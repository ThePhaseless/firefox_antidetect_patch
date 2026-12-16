// page.requestGC() releases the memory of the browser, and answers when the release is done.
//
// Heap.collectGarbage asked for a collection (the two notifications the content processes hear, a forced GC and CC in the
// parent) and answered at once. It now also asks the engine for what about:memory's "Minimize memory usage" does
// (nsIMemoryReporterManager.minimizeMemoryUsage) and answers only when the engine calls back.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

// The engine, as far as the command uses it: what was asked of it, in order, and the callback of the release.
function engine() {
  const asked = [];
  const manager = { minimizeMemoryUsage: callback => { asked.push('minimizeMemoryUsage'); manager.released = callback; } };
  const anything = new Proxy(function () {}, { get: () => class {} });
  const scope = {
    Components: {
      classes: { '@mozilla.org/memory-reporter-manager;1': { getService: iface => { assert.equal(iface, 'nsIMemoryReporterManager'); return manager; } } },
      interfaces: { nsIMemoryReporterManager: 'nsIMemoryReporterManager' },
      utils: { forceGC: () => asked.push('forceGC'), forceCC: () => asked.push('forceCC') },
      results: {},
    },
    Services: { obs: { notifyObservers: (subject, topic) => asked.push(topic) } },
    ChromeUtils: { importESModule: () => anything },
    dump() {},
  };
  const { PageHandler } = load('protocol/PageHandler.js', scope, ['PageHandler']);
  return { asked, manager, collectGarbage: () => PageHandler.prototype['Heap.collectGarbage'].call({}) };
}

const turn = () => new Promise(resolve => setTimeout(resolve, 0));

test('the command asks for the collection, then for the release of the memory, once', async () => {
  const { asked, manager, collectGarbage } = engine();
  const answer = collectGarbage();
  await turn();
  assert.deepEqual(asked, ['child-gc-request', 'forceGC', 'child-cc-request', 'forceCC', 'minimizeMemoryUsage']);
  manager.released();
  await answer;
});

test('the command answers when the engine says the release is done, not before', async () => {
  const { manager, collectGarbage } = engine();
  let answered = false;
  const answer = collectGarbage().then(() => { answered = true; });
  await turn();
  assert.equal(answered, false, 'the command answered while the release was still running');
  manager.released();
  await answer;
  assert.equal(answered, true);
});
