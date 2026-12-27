// B322: the kinds of world a client declares, and the global each one gets.
//
// The caller's code (page.evaluate and the like) ran in the page's own realm,
// so a call to a standard API went through whatever the page had put in its
// place: a bot-challenge page wraps Document.prototype.querySelector in a
// Proxy, and one lookup of its token field from an evaluate got the clearance
// refused, 11 pairs out of 11. The client now declares a 'caller' world, a
// sandbox with the page's principal and hybrid Xrays (the C++ is in
// js/xpconnect/wrappers/XrayWrapper.h). These tests pin what FrameTree builds
// for each declaration; what the hybrid view resolves is measured in a browser.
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

const sandboxes = [];
const { FrameTree, Frame, CLOSED_SHADOW_ROOTS_SOURCE, closedShadowRootOf, closedShadowRootsOf } = load('content/FrameTree.js', {
  Components: {
    interfaces: {},
    results: {},
    utils: {
      Sandbox(principal, options) {
        const sandbox = { principal, options };
        sandboxes.push(sandbox);
        return sandbox;
      },
      exportFunction: (chromeFunction, sandbox) => {
        (sandbox.ran ??= []).push('export ' + chromeFunction.name);
        return { chromeFunction, sandbox };
      },
      evalInSandbox: (source, sandbox) => {
        (sandbox.ran ??= []).push('evalInSandbox');
        return (...exported) => {
          for (const given of exported)
            assert.equal(given.sandbox, sandbox);
          (sandbox.given ??= []).push([source, ...exported.map(given => given.chromeFunction)]);
        };
      },
    },
  },
  ChromeUtils: { importESModule: () => ({ Helper: class {} }) },
  dump: () => {},
}, ['FrameTree', 'Frame', 'CLOSED_SHADOW_ROOTS_SOURCE', 'closedShadowRootOf', 'closedShadowRootsOf']);

const dw = { name: 'the page window' };

function globalFor(kind) {
  sandboxes.length = 0;
  return Frame.prototype._createGlobal.call({ domWindow: () => dw }, kind);
}

test('the caller\'s world is a sandbox with the page\'s principal and hybrid Xrays', () => {
  const global = globalFor('caller');
  assert.equal(sandboxes.length, 1);
  // the page's principal itself, not the extended [dw]: the page must read
  // what the caller writes and passes, as it did in its own realm
  assert.equal(global.principal, dw);
  assert.equal(global.options.sandboxPrototype, dw);
  assert.equal(global.options.hybridXrays, true);
  // hybridXrays replaces wantXrays: the engine refuses the two together
  assert.equal(global.options.wantXrays, false);
  assert.equal(global.options.wantComponents, false);
  assert.equal(global.options.wantExportHelpers, false);
  // born in the system zone: CanShareCompartmentWith only looks in the page's zone, so it needs no guard of ours
  assert.equal(global.options.sameZoneAs, undefined);
  // the caller's world has the page's principal: a closed root is closed to it, as to the page
  assert.equal(global.given, undefined);
});

test('the isolated world keeps the extended principal and plain Xrays', () => {
  const global = globalFor('isolated');
  // an array from the module's realm: compared by its elements
  assert.equal(global.principal.length, 1);
  assert.equal(global.principal[0], dw);
  assert.equal(global.options.wantXrays, true);
  assert.equal(global.options.hybridXrays, undefined);
  // and nothing runs in it at its birth: the closed shadow roots come with the client's first code (below)
  assert.equal(global.ran, undefined);
});

// The real ExecutionContext of Runtime.js, over a debuggee that writes down, in the global's `ran`, what runs there.
const runtimeScope = vm.createContext({
  Debugger: Object.assign(function Debugger() {}, { Object: class {} }),
  Cu: {
    exportFunction: (chromeFunction, global, { defineAs }) => (global.ran ??= []).push('binding ' + defineAs),
    waiveXrays: object => object,
    isRemoteProxy: () => false,
    isDeadWrapper: () => false,
  },
  Services: { prefs: { getBoolPref: (name, fallback) => fallback } },
});
vm.runInContext(fs.readFileSync(path.join(ROOT, 'content/Runtime.js'), 'utf8'), runtimeScope);
const Runtime = vm.runInContext('Runtime', runtimeScope);

function worldOf(kind, domWindow = { document: {} }) {
  const runtime = {
    _debugger: {
      addDebuggee: global => ({
        executeInGlobal: source => {
          (global.ran ??= []).push('run ' + source);
          return { return: source.startsWith('((') ? { callable: true, apply: () => ({ return: 2 }) } : 1 };
        },
      }),
    },
    _executionContexts: new Map(),
    _windowToExecutionContext: new Map(),
    events: { onExecutionContextCreated: vm.runInContext('createEvent()', runtimeScope) },
    createExecutionContext: Runtime.prototype.createExecutionContext,
  };
  const frame = {
    _runtime: runtime,
    _worldNameToContext: new Map(),
    domWindow: () => domWindow,
    id: () => 'frame',
    _createGlobal: Frame.prototype._createGlobal,
    _runInitScripts: Frame.prototype._runInitScripts,
  };
  const world = Frame.prototype._createWorldContext.call(frame, 'w', kind);
  return { frame, world, global: world.contextGlobal() };
}

const INSTALLED = ['evalInSandbox', 'export closedShadowRootOf', 'export closedShadowRootsOf'];

test('nothing runs at the birth of an isolated world, not even the empty init script that declares it', () => {
  const { frame, world, global } = worldOf('isolated');
  const made = { scriptsRun: 0 };
  frame._runInitScripts(world, { _scriptsToEvaluateOnNewDocument: [''] }, made);
  // the script still counts: the notification of the window keeps or remakes the contexts as before
  assert.equal(made.scriptsRun, 1);
  assert.deepEqual(global.ran ?? [], []);
});

test('the first code of the client finds the closed shadow roots, added once', async () => {
  const first = {
    evaluateScript: world => world.evaluateScript('1'),
    evaluateFunction: world => world.evaluateFunction('() => 2', []),
    evaluateScriptSafely: world => world.evaluateScriptSafely('1'),
  };
  for (const [name, evaluate] of Object.entries(first)) {
    const { world, global } = worldOf('isolated');
    await evaluate(world);
    await world.evaluateScript('1');
    await world.evaluateFunction('() => 2', []);
    assert.deepEqual(global.ran.slice(0, 3), INSTALLED, name);
    assert.equal(global.ran.filter(step => !step.startsWith('run ')).length, 3, name);
    assert.equal(global.given.length, 1, name);
    assert.equal(global.given[0][0], CLOSED_SHADOW_ROOTS_SOURCE, name);
    assert.equal(global.given[0][1], closedShadowRootOf, name);
    assert.equal(global.given[0][2], closedShadowRootsOf, name);
  }
});

test('a binding of an isolated world is named after the two functions, as when they came at its birth', () => {
  const { world, global } = worldOf('isolated');
  world.addBinding('exposed', 'script of the binding');
  assert.deepEqual(global.ran, [...INSTALLED, 'binding exposed', 'run script of the binding']);
});

test('the caller\'s world and the serialization sandbox get no closed shadow root', async () => {
  const { world, global } = worldOf('caller');
  await world.evaluateScript('1');
  assert.deepEqual(global.ran, ['run 1']);
  const frame = { domWindow: () => ({}), _createGlobal: Frame.prototype._createGlobal };
  assert.equal(Frame.prototype._ensureSerializationSandbox.call(frame).ran, undefined);
});

test('a first evaluation in a world whose window has left is that context destroyed', async () => {
  const window = { document: {} };
  const { world } = worldOf('isolated', window);
  window.closed = true;
  world._pendingCompletion = () => {
    throw new Error('Permission denied to access property "document" on cross-origin object');
  };
  await assert.rejects(world.evaluateScript('1'), /^Error: Execution context was destroyed!$/);
  window.closed = false;
  await assert.rejects(world.evaluateScript('1'), /Permission denied/);
});

// The source of the isolated world run over a stand-in: a `shadowRoot` getter that answers like the engine's (the
// open root, null on a closed one), chrome's `openOrClosedShadowRoot` and a document's `getConnectedShadowRoots`.
// `born` lists the names of the window the source read while the world was being made.
function worldWithShadowRoots(roots = []) {
  const world = vm.createContext({});
  const born = [];
  const Element = vm.runInContext(`(class {
    constructor(root) { this.openOrClosedShadowRoot = root; }
    get shadowRoot() {
      return this.openOrClosedShadowRoot?.mode === 'open' ? this.openOrClosedShadowRoot : null;
    }
  })`, world);
  const document = { getConnectedShadowRoots: () => roots };
  for (const [name, value] of Object.entries({ Element, document }))
    Object.defineProperty(world, name, { get: () => (born.push(name), value) });
  const asked = [];
  vm.runInContext(CLOSED_SHADOW_ROOTS_SOURCE, world)(
    element => (asked.push(element), closedShadowRootOf(element)), closedShadowRootsOf);
  return { world, asked, born: [...born], Element };
}

const shadowRoot = (mode, uaWidget = false, host = {}) => ({ mode, host, isUAWidget: () => uaWidget });

test('the isolated world is born without reading a name of the window or touching its prototypes', () => {
  const { born, Element } = worldWithShadowRoots();
  assert.deepEqual(born, []);
  assert.deepEqual(Object.getOwnPropertyNames(Element.prototype), ['constructor', 'shadowRoot']);
});

test('one element: an open root natively, a closed one through chrome, never the browser\'s own widget', () => {
  const { world, asked, Element } = worldWithShadowRoots();
  const open = shadowRoot('open');
  const closed = shadowRoot('closed');
  for (const [held, read] of [[open, open], [closed, closed], [shadowRoot('closed', true), null], [null, null]]) {
    asked.length = 0;
    assert.equal(world.openOrClosedShadowRoot(new Element(held)), read);
    assert.equal(asked.length, held === open ? 0 : 1);
  }
});

test('a walk: the closed roots of the document by host, without the open ones and the widgets', () => {
  const closed = shadowRoot('closed');
  const { world } = worldWithShadowRoots([shadowRoot('open'), closed, shadowRoot('closed', true)]);
  const entries = [...world.closedShadowRoots()];
  assert.equal(entries.length, 1);
  assert.equal(entries[0][0], closed.host);
  assert.equal(entries[0][1], closed);
});

test('the main world is the page\'s own window, and no sandbox', () => {
  assert.equal(globalFor('main'), dw);
  assert.equal(sandboxes.length, 0);
});

function worlds() {
  return {
    _isolatedWorlds: new Map(),
    frames: () => [],
    _ensureWorld: FrameTree.prototype._ensureWorld,
    setInitScripts: FrameTree.prototype.setInitScripts,
  };
}

test('a declared kind is the world\'s kind, and the main world has none', () => {
  const t = worlds();
  t.setInitScripts([
    { script: '', worldName: '__ctx_aux__' },
    { script: '', worldName: '__ctx_caller__', worldKind: 'caller' },
    { script: 'window.x = 1' },
  ]);
  assert.equal(t._isolatedWorlds.get('__ctx_aux__')._kind, 'isolated');
  assert.equal(t._isolatedWorlds.get('__ctx_caller__')._kind, 'caller');
  assert.equal(t._isolatedWorlds.get('')._kind, null);
});

test('a world declared again keeps its kind, and another kind is refused', () => {
  const t = worlds();
  t.setInitScripts([{ script: '', worldName: 'w', worldKind: 'caller' }]);
  // the whole list again, as every client sends it: same kind, accepted
  t.setInitScripts([{ script: '', worldName: 'w', worldKind: 'caller' }]);
  // a binding names the world without a kind: it stays what it was
  assert.equal(t._ensureWorld('w')._kind, 'caller');
  assert.throws(() => t._ensureWorld('w', 'isolated'), /already a caller world/);
});

test('a kind for the main world, or a kind nobody defined, is refused', () => {
  const t = worlds();
  assert.throws(() => t._ensureWorld('', 'caller'), /needs a worldName/);
  assert.throws(() => t._ensureWorld('w', 'page'), /one of: isolated, caller/);
});

test('a frame builds each world as its kind was declared', () => {
  const declared = new Map([['w', { _kind: 'caller' }], ['u', { _kind: 'isolated' }]]);
  const frame = {
    _frameTree: { _isolatedWorlds: declared },
    _createWorldContext: (name, kind) => [name, kind],
  };
  assert.deepEqual(Frame.prototype._createIsolatedContext.call(frame, 'w'), ['w', 'caller']);
  assert.deepEqual(Frame.prototype._createIsolatedContext.call(frame, 'u'), ['u', 'isolated']);
});

// A navigation away from a page the back-forward cache keeps starts the new
// document in another process, which gets the context's init scripts and
// bindings at once. The bindings went first: one for the caller's world made it
// an isolated world, the init scripts' declaration of it as 'caller' was then
// refused, and the document never committed. Measured on firefox-53: after a
// client added a binding to the caller's world, every navigation timed out.
test('a new process takes the init scripts before the bindings, so a binding does not decide a world\'s kind', () => {
  const t = {
    ...worlds(),
    addBinding: FrameTree.prototype.addBinding,
    applyCrossProcessState: FrameTree.prototype.applyCrossProcessState,
  };
  t.applyCrossProcessState(
    [{ script: '', worldName: '__ctx_caller__', worldKind: 'caller' }],
    [{ worldName: '__ctx_caller__', name: 'exposed', script: '' }]);
  const world = t._isolatedWorlds.get('__ctx_caller__');
  assert.equal(world._kind, 'caller');
  assert.equal(world._bindings.get('exposed'), '');
});

test('the content process starts its frame tree through that order', () => {
  const main = fs.readFileSync(path.join(ROOT, 'content/main.js'), 'utf8');
  const start = main.slice(main.indexOf('data.frameTree = new FrameTree('), main.indexOf('data.channel = new SimpleChannel('));
  assert.match(start, /applyCrossProcessState\(/);
  assert.doesNotMatch(start, /\.addBinding\(/);
});

// Every `Cu.Sandbox(...)` call of Juggler, as its source text.
function sandboxCalls(dir) {
  const calls = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const file = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (entry.name !== 'tests')
        calls.push(...sandboxCalls(file));
    } else if (/\.m?js$/.test(entry.name)) {
      const source = fs.readFileSync(file, 'utf8');
      for (let at = source.indexOf('Cu.Sandbox('); at !== -1; at = source.indexOf('Cu.Sandbox(', at + 1)) {
        let end = at + 'Cu.Sandbox'.length;
        let depth = 0;
        do {
          depth += { '(': 1, ')': -1 }[source[end]] ?? 0;
          end++;
        } while (depth && end < source.length);
        calls.push({ file: entry.name, text: source.slice(at, end) });
      }
    }
  }
  return calls;
}

// A hybrid sandbox in the page's zone could be offered to CanShareCompartmentWith as a compartment to share, and
// Mozilla's check refuses only wantXrays: with sameZoneAs added to one, the guard we removed would be needed again.
test('no hybrid sandbox takes the page\'s zone, and a sandbox that does has plain Xrays', () => {
  const calls = sandboxCalls(ROOT);
  assert.ok(calls.length >= 3, 'the scan found Juggler\'s sandboxes');
  for (const { file, text } of calls) {
    if (text.includes('hybridXrays'))
      assert.ok(!text.includes('sameZoneAs'), `${file}: ${text}`);
    if (text.includes('sameZoneAs'))
      assert.match(text, /wantXrays: true/, `${file}: ${text}`);
  }
});
