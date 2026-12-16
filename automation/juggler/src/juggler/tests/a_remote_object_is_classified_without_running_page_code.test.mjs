// Juggler tells a RegExp from a Map from an Error by the internal class of the object, and runs no code of the page to know it.
//
// `_createRemoteObject` asked `o instanceof Constructor` of the page's global (the window; in a worker the debuggee global through
// executeInGlobalWithBindings). `instanceof` reads `Constructor[Symbol.hasInstance]`: a page that redefines it on RegExp, Date and
// the others runs its own code on every object `evaluate` returns, which retail Firefox never does. The same went for `_getResult`
// and `e instanceof Error` on a thrown value. The class now comes from `Debugger.Object.prototype.class`, which the engine reads
// without running code; a subclass or a cross-realm object is classified by that internal class, as CDP does.
//
// The page below has a counter on `Symbol.hasInstance` of every constructor it owns. The test fakes the Debugger.Object (the
// class and the object it refers to) and the debuggee, and loads the real Runtime.js, as the other tests of the content do.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const SOURCE = fs.readFileSync(
  path.join(path.dirname(fileURLToPath(import.meta.url)), '..', 'content', 'Runtime.js'), 'utf8');

const NAMES = ['RegExp', 'Date', 'Map', 'Set', 'WeakMap', 'WeakSet', 'Error', 'Promise',
  'Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array',
  'Float32Array', 'Float64Array'];

// The page's global: every constructor `instanceof` could ask has a Symbol.hasInstance that counts, then answers as the engine would.
// With `lie`, the page also makes every one of them answer true.
function pageGlobal(counter, lie) {
  const global = {};
  for (const name of NAMES) {
    const native = globalThis[name];
    const constructor = function () {};
    Object.defineProperty(constructor, Symbol.hasInstance, {
      value: value => { counter.hasInstance.push(name); return lie || value instanceof native; },
    });
    global[name] = constructor;
  }
  return global;
}

// A Debugger.Object as the engine hands it: its class, the object it refers to, and nothing that runs the page.
class FakeDebuggerObject {
  constructor(className, raw, { isProxy = false } = {}) {
    this.class = className;
    this.isProxy = isProxy;
    this._raw = raw;
  }
  unsafeDereference() { return this._raw; }
}

function context({ worker = false, lie = false } = {}) {
  const scope = { Debugger: function Debugger() {} };
  scope.Debugger.Object = FakeDebuggerObject;
  vm.createContext(scope);
  vm.runInContext(SOURCE, scope);
  const ExecutionContext = vm.runInContext('ExecutionContext', scope);
  const ctx = Object.create(ExecutionContext.prototype);
  const counter = { hasInstance: [], evaluated: [] };
  const global = pageGlobal(counter, lie);
  ctx._remoteObjects = new Map();
  ctx._domWindow = worker ? null : global;
  // The debuggee evaluates in the page: what the old worker code and the old `_getResult` asked of it. Nothing may ask for more.
  ctx._debuggee = {
    makeDebuggeeValue: value => value,
    executeInGlobalWithBindings: (source, bindings) => {
      counter.evaluated.push(source);
      const value = bindings.o instanceof FakeDebuggerObject ? bindings.o._raw : bindings.o;
      if (source === 'o instanceof this[className]')
        return { return: value instanceof global[bindings.className] };
      if (source === 'e instanceof Error')
        return { return: (bindings.e instanceof FakeDebuggerObject ? bindings.e._raw : bindings.e) instanceof global.Error };
      throw new Error('unexpected evaluation: ' + source);
    },
  };
  ctx._serialize = value => ({ serialized: value });
  return { ctx, counter, scope };
}

for (const where of ['a window', 'a worker']) {
  const worker = where === 'a worker';
  const CASES = [
    ['RegExp', /x/, 'regexp'],
    ['Date', new Date(0), 'date'],
    ['Map', new Map(), 'map'],
    ['Set', new Set(), 'set'],
    ['WeakMap', new WeakMap(), 'weakmap'],
    ['WeakSet', new WeakSet(), 'weakset'],
    ['Promise', Promise.resolve(), 'promise'],
    ['Error', new Error('x'), 'error'],
    ['TypeError', new TypeError('x'), 'error'],
    ['RangeError', new RangeError('x'), 'error'],
    ['DOMException', new Error('stands for a DOMException'), 'error'],
    ['Int8Array', new Int8Array(1), 'typedarray'],
    ['Uint8Array', new Uint8Array(1), 'typedarray'],
    ['Uint8ClampedArray', new Uint8ClampedArray(1), 'typedarray'],
    ['Int16Array', new Int16Array(1), 'typedarray'],
    ['Uint16Array', new Uint16Array(1), 'typedarray'],
    ['Int32Array', new Int32Array(1), 'typedarray'],
    ['Uint32Array', new Uint32Array(1), 'typedarray'],
    ['Float32Array', new Float32Array(1), 'typedarray'],
    ['Float64Array', new Float64Array(1), 'typedarray'],
    // Not distinguished by the protocol: the client gets no subtype, as before.
    ['Object', {}, undefined],
    ['Function', () => 1, undefined],
    ['ArrayBuffer', new ArrayBuffer(1), undefined],
    ['DataView', new DataView(new ArrayBuffer(1)), undefined],
  ];

  for (const [className, raw, subtype] of CASES) {
    test(`${where}: an object of class ${className} is ${subtype ?? 'plain'} and the page's Symbol.hasInstance is never called`, () => {
      const { ctx, counter } = context({ worker });
      const remote = ctx._createRemoteObject(new FakeDebuggerObject(className, raw));
      assert.equal(remote.subtype, subtype);
      assert.equal(remote.type, typeof raw);
      assert.deepEqual(counter.hasInstance, [], 'the page counted its own Symbol.hasInstance');
      assert.deepEqual(counter.evaluated, [], 'something was evaluated in the page');
    });
  }

  test(`${where}: a page that makes every Symbol.hasInstance answer true does not turn a plain object into a RegExp`, () => {
    const { ctx, counter } = context({ worker, lie: true });
    const remote = ctx._createRemoteObject(new FakeDebuggerObject('Object', {}));
    assert.equal(remote.subtype, undefined);
    assert.deepEqual(counter.hasInstance, []);
  });
}

test('a subclass instance and an object of another realm are classified by their internal class', () => {
  const { ctx, counter } = context();
  class Sub extends RegExp {}
  const otherRealm = vm.runInNewContext('/x/');
  assert.ok(!(otherRealm instanceof RegExp), 'the fixture is from another realm');
  assert.equal(ctx._createRemoteObject(new FakeDebuggerObject('RegExp', new Sub('x'))).subtype, 'regexp');
  assert.equal(ctx._createRemoteObject(new FakeDebuggerObject('RegExp', otherRealm)).subtype, 'regexp');
  assert.deepEqual(counter.hasInstance, []);
});

test('a proxy, an array and a null keep their subtype before the class is read', () => {
  const { ctx } = context();
  assert.equal(ctx._createRemoteObject(new FakeDebuggerObject('Object', {}, { isProxy: true })).subtype, 'proxy');
  assert.equal(ctx._createRemoteObject(new FakeDebuggerObject('Array', [])).subtype, 'array');
  assert.equal(ctx._createRemoteObject(new FakeDebuggerObject('Object', null)).subtype, 'null');
});

test('a primitive and a symbol are not objects of any class', () => {
  const { ctx, counter } = context();
  const five = ctx._createRemoteObject(5); // an object of the other realm: its keys and its value are compared, never its prototype
  assert.deepEqual(Object.keys(five), ['value']);
  assert.strictEqual(five.value, 5);
  assert.equal(ctx._createRemoteObject(Symbol('s')).type, 'symbol');
  assert.deepEqual(counter.hasInstance, []);
});

test('a thrown error is told by its class, a thrown string is not an error, and the page is never asked `instanceof`', () => {
  const { ctx, counter } = context();
  const details = {};
  ctx._getResult({ throw: new FakeDebuggerObject('TypeError', new TypeError('x')) }, details);
  assert.ok('text' in details, 'an error has a text (what it says is the test of the message and the stack)');
  const thrownString = {};
  ctx._getResult({ throw: 'a string' }, thrownString);
  assert.deepEqual(JSON.parse(JSON.stringify(thrownString)), { value: { serialized: 'a string' } });
  const thrownObject = {};
  ctx._getResult({ throw: new FakeDebuggerObject('Object', {}) }, thrownObject);
  assert.ok('value' in thrownObject && !('text' in thrownObject));
  assert.deepEqual(counter.hasInstance, []);
  assert.ok(!counter.evaluated.some(source => /instanceof/.test(source)), 'an instanceof was evaluated in the page');
});
