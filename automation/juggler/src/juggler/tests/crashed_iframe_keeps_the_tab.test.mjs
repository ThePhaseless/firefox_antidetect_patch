// The crash of an iframe's process does not close the tab.
//
// With a process per site (Fission), an out-of-process iframe's BrowserParent has the TAB's <browser> as its owner
// element (BrowserBridgeParent::Init, SetOwnerElement), so Firefox reports the crash of an iframe on the tab's
// <browser> too. A page whose only broken part was one iframe must not be closed, and the client must not be told the
// whole page crashed. Firefox says which is which: `FrameCrashedEvent.isTopFrame` and `browsingContextId`.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const code = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8')
    .replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

test('the page listens on its browser for both of Firefox\'s crash events', () => {
  const registry = code('TargetRegistry.js');
  for (const name of ['oop-browser-crashed', 'oop-browser-buildid-mismatch']) {
    assert.match(registry, new RegExp(
        `helper\\.addEventListener\\(this\\._linkedBrowser, '${name}', event => this\\._onProcessCrashed\\(event\\)\\)`));
  }
});

test('the target names the crashed frame the way the content side does, and tells the client it is detached, not crashed', () => {
  const registry = code('TargetRegistry.js');
  const method = registry.slice(registry.indexOf('frameCrashed(browsingContext) {'));
  const frameCrashed = method.slice(0, method.indexOf('\n  }\n') + 4);
  assert.match(frameCrashed, /helper\.browsingContextToFrameId\(browsingContext\)/);
  assert.match(frameCrashed, /Events\.FrameCrashed/);
  assert.doesNotMatch(frameCrashed, /Events\.Crashed|closeCrashedTab|dispose\(/);

  // the page handler forgets the frame and the frames below it as it forgets a frame the lifecycle detached, which is
  // what tells the client (`Page.frameDetached`) for those it knows
  const handler = code('protocol/PageHandler.js');
  const wiring = handler.slice(handler.indexOf('PageTarget.Events.FrameCrashed'));
  assert.match(wiring.slice(0, 500), /framesBelow\(frameId\)[\s\S]*this\._onFrameDetached\(id\)/);
  assert.doesNotMatch(wiring.slice(0, 500), /emitEvent\('Page\.frameDetached'/);
  // and the mux ends the roots of the crashed frame before the client is told
  assert.match(frameCrashed, /this\._contentMux\.disposeRootsOf\(browsingContext\);\s*this\.emit\(/);
});

// The behaviour, from the real file: the real handler run in a vm with the platform around it stubbed.
function registryClasses(browsingContexts, later) {
  const source = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8').replace(/^export /gm, '');
  const scope = {
    Components: { results: {}, interfaces: {}, utils: {} },
    Ci: {}, Cc: {},
    Services: {
      obs: { addObserver() {}, removeObserver() {} },
      ppmm: { sharedData: { has: () => false, delete() {}, flush() {} } },
      tm: { dispatchToMainThread: callback => later.push(callback) },
    },
    BrowsingContext: { get: id => browsingContexts.get(id) || null },
    ChromeUtils: { generateQI: () => () => {}, importESModule: () => new Proxy({}, { get: () => class {} }) },
    dump: () => {},
  };
  vm.createContext(scope);
  vm.runInContext(source + '\n;globalThis.__registry = { TargetRegistry, PageTarget };', scope);
  return scope.__registry;
}

// What the handler did during the event's dispatch, and what it left for after it.
function crash(browsingContexts, event) {
  const later = [];
  const { PageTarget } = registryClasses(browsingContexts, later);
  const calls = [];
  const target = {
    emit: name => calls.push(['emit', name === PageTarget.Events.Crashed ? 'Crashed' : 'other']),
    dispose: () => calls.push(['dispose']),
    closeCrashedTab: () => calls.push(['closeCrashedTab']),
    frameCrashed: bc => calls.push(['frameCrashed', bc.id]),
  };
  PageTarget.prototype._onProcessCrashed.call(target, event);
  const during = calls.splice(0);
  later.forEach(callback => callback());
  return { during, after: calls };
}

test('the crash of an iframe that is still there is the frame, not the tab', () => {
  const contexts = new Map([[11, { id: 11 }]]);
  assert.deepEqual(crash(contexts, { isTopFrame: false, browsingContextId: 11 }),
      { during: [['frameCrashed', 11]], after: [] });
});

test('the crash of the tab\'s process is told, the target disposed, and the tab closed after the dispatch', () => {
  assert.deepEqual(crash(new Map(), { isTopFrame: true, browsingContextId: 1 }),
      { during: [['emit', 'Crashed'], ['dispose']], after: [['closeCrashedTab']] });
});

// An iframe removed, or a page that navigates, in the same turn as the crash of the iframe's process: the event names a
// context that is gone by the time it is read. That is not the tab crashing.
test('a crash of a frame that is already gone leaves the tab alone', () => {
  assert.deepEqual(crash(new Map(), { isTopFrame: false, browsingContextId: 15032385537 }),
      { during: [], after: [] });
});
