// The root of a frame that lives in another process than its parent starts on an initial about:blank that is still
// uncommitted, and Juggler made and told the client the contexts of it: a client that took one of them lost it under
// its evaluate when the document of the frame committed. Those contexts are no longer made; the document that
// commits gets its own, and every other document (a page, a popup, a frame of the parent's process) is as before.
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

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Ci: {},
  ChromeUtils: { importESModule: () => ({}) },
}, ['Helper']);

const { Frame } = load('content/FrameTree.js', {
  Components: { interfaces: {}, results: {}, utils: {} },
  ChromeUtils: { importESModule: () => ({ Helper }) },
  dump: () => {},
}, ['Frame']);

function frameOnBlank({ isRoot, parent, uncommitted }) {
  const browsingContext = { parent };
  const window = {
    location: { href: 'about:blank' },
    document: { isUncommittedInitialDocument: uncommitted },
    windowGlobalChild: { innerWindowId: 7 },
  };
  const told = [];
  const scriptsRun = [];
  const frame = Object.create(Frame.prototype);
  Object.assign(frame, {
    _browsingContext: browsingContext,
    _url: '',
    _worldNameToContext: new Map(),
    _runtime: { destroyExecutionContext: () => {} },
    _frameTree: {
      _rootBrowsingContext: isRoot ? browsingContext : {},
      _webSocketEventService: { addListener: () => {} },
      _isolatedWorlds: new Map([['', { _bindings: new Map(), _scriptsToEvaluateOnNewDocument: ['init()'] }]]),
      emit: () => {},
    },
    _removeWebSocketListener: () => {},
    domWindow: () => window,
    _createWorldContext(name) {
      told.push(name);
      this._worldNameToContext.set(name, {
        addBinding: () => {},
        evaluateScriptSafely: script => scriptsRun.push(script),
      });
    },
  });
  return { frame, window, told, scriptsRun };
}

test('the transient blank of a frame of another process gets no context and runs no init script', () => {
  const { frame, told, scriptsRun } = frameOnBlank({ isRoot: true, parent: {}, uncommitted: true });
  frame._onGlobalObjectCleared();
  assert.deepEqual(told, []);
  assert.deepEqual(scriptsRun, []);
});

test('the document that commits in that frame gets its contexts and its init script', () => {
  const { frame, window, told, scriptsRun } = frameOnBlank({ isRoot: true, parent: {}, uncommitted: true });
  frame._onGlobalObjectCleared();
  window.document = { isUncommittedInitialDocument: false };
  window.windowGlobalChild = { innerWindowId: 8 };
  frame._onGlobalCreated();
  assert.deepEqual(told, ['']);
  assert.deepEqual(scriptsRun, ['init()']);
});

for (const [what, shape] of [
  ['a page or a popup on about:blank', { isRoot: true, parent: null, uncommitted: true }],
  ['a frame of the process of its parent', { isRoot: false, parent: {}, uncommitted: true }],
  ['a committed about:blank of a frame of another process', { isRoot: true, parent: {}, uncommitted: false }],
]) {
  test(`${what} has its contexts as before`, () => {
    const { frame, told, scriptsRun } = frameOnBlank(shape);
    frame._onGlobalObjectCleared();
    assert.deepEqual(told, ['']);
    assert.deepEqual(scriptsRun, ['init()']);
  });
}
