// A value a worker's evaluate throws that is not an error is described through the Debugger, and no getter of the page runs.
//
// In a window the thrown value is serialized in the serialization sandbox, which sees the page's object through an Xray (an Xray does
// not expose an accessor property: js/xpconnect/wrappers/XrayWrapper.cpp:330-338). A worker has only its own global, and
// JSON.stringify of the live object there ran its getters and its toJSON: `throw {a: 1, get b() { count(); return 2; }}` was
// counted by the page. The object is now walked with the Debugger (own enumerable properties; a data property is its value, an
// accessor only if it is a safe native getter, otherwise absent) and the result is what JSON gives for plain data.
//
// The debuggee of the context below stringifies the LIVE object as the real engine does in a worker (any getter runs and counts);
// the code must not ask it. The real Runtime.js is loaded in a vm, as the other tests of the content do.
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

class FakeFunction {
  constructor({ script, call }) {
    this.callable = true;
    this.class = 'Function';
    this.script = script;
    this.call = call;
  }
  unwrap() { return this; }
  isNativeGetterWithJitInfo() { return false; }
  isSameNative() { return false; }
}

// A Debugger.Object that stands for `live`, the page's real object: its descriptors are those of `live`, read without running a getter.
class FakeObject {
  constructor(live, seen, { className = 'Object' } = {}) {
    this.class = className;
    this._live = live;
    this._seen = seen;
    this.callable = typeof live === 'function';
    this.isProxy = false;
    this.isError = false;
  }
  unwrap() { return this; }
  unsafeDereference() { return this._live; }
  getOwnPropertyNames() { return Object.getOwnPropertyNames(this._live); }
  getOwnPropertyDescriptor(name) {
    const descriptor = Object.getOwnPropertyDescriptor(this._live, name);
    if (!descriptor)
      return descriptor;
    const result = { enumerable: descriptor.enumerable };
    if ('value' in descriptor) {
      result.value = wrap(descriptor.value, this._seen);
    } else {
      // The page's getter: it has a script, and calling it runs the page.
      result.get = new FakeFunction({ script: {}, call: thisArg => { this._seen.page++; return { return: wrap(descriptor.get.call(thisArg._live), this._seen) }; } });
      result.set = undefined;
    }
    return result;
  }
}

function wrap(value, seen) {
  if ((typeof value === 'object' && value !== null) || typeof value === 'function')
    return new FakeObject(value, seen, { className: Array.isArray(value) ? 'Array' : value instanceof Date ? 'Date' : 'Object' });
  return value;
}

// The page worker, as a page can leave it: JSON.stringify, Object.keys, Object.getOwnPropertyDescriptor and Object.defineProperty
// replaced by functions that count and then do what the native did. Whatever is evaluated in the worker's global runs against these.
function pageWorker() {
  const page = vm.createContext({});
  vm.runInContext(`
    var calls = { stringify: 0, keys: 0, getOwnPropertyDescriptor: 0, defineProperty: 0 };
    [[JSON, 'stringify'], [Object, 'keys'], [Object, 'getOwnPropertyDescriptor'], [Object, 'defineProperty']].forEach(([owner, name]) => {
      const native = owner[name];
      owner[name] = function (...args) { calls[name]++; return native.apply(this, args); };
    });`, page);
  return { page, calls: () => JSON.parse(JSON.stringify(vm.runInContext('calls', page))) };
}
const NO_CALLS = { stringify: 0, keys: 0, getOwnPropertyDescriptor: 0, defineProperty: 0 };

function workerContext(seen, pageContext = null) {
  const scope = { Debugger: function Debugger() {} };
  scope.Debugger.Object = FakeObject;
  vm.createContext(scope);
  vm.runInContext(SOURCE, scope);
  const ExecutionContext = vm.runInContext('ExecutionContext', scope);
  const ctx = Object.create(ExecutionContext.prototype);
  // A worker: no serialization global, the context's own debuggee is the serializer.
  ctx._serializationGlobalFactory = null;
  ctx._serializationGlobal = null;
  ctx._serializationDebuggeeCache = null;
  ctx._jsonStringifyObject = null;
  ctx._remoteObjects = new Map();
  ctx._debuggee = {
    // What the engine does in the worker: it evaluates in the page worker's global (the one `pageContext` stands for).
    executeInGlobal: source => {
      seen.evaluated.push('executeInGlobal');
      return { return: pageContext ? vm.runInContext(source, pageContext) : 'the stringify of the page' };
    },
    // ...and JSON.stringify runs on the live object, with the page worker's own JSON.
    executeInGlobalWithBindings: (source, bindings) => {
      seen.evaluated.push(source);
      if (source === 'stringify(e)') {
        const live = bindings.e.unsafeDereference();
        const text = typeof bindings.stringify === 'function' ? bindings.stringify(live) : JSON.stringify(live);
        return { return: text };
      }
      throw new Error('unexpected evaluation: ' + source);
    },
  };
  return ctx;
}

const thrown = (live, seen) => ({ throw: wrap(live, seen) });
const plain = value => JSON.parse(JSON.stringify(value));

test('a worker throws {a: 1, get b() {...}}: the getter is not run and the value describes a', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const details = {};
  ctx._getResult(thrown({ a: 1, get b() { seen.page++; return 2; } }, seen), details);
  assert.equal(seen.page, 0, 'a getter the page wrote was run');
  assert.deepEqual(seen.evaluated, [], 'something was evaluated in the page');
  assert.deepEqual(plain(details), { value: { a: 1 } });
});

test('a worker throws a plain object: nested data keeps its shape, as JSON gives it', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const live = { s: 'x', n: -0, nan: NaN, big: 1e21, t: true, nul: null, u: undefined, f() {}, list: [1, undefined, 'z', { deep: [] }], inner: { k: 'v' }, ['__proto__']: 1 };
  Object.defineProperty(live, 'hidden', { value: 1, enumerable: false });
  Object.defineProperty(live, Symbol.for('s'), { value: 1, enumerable: true });
  const details = {};
  ctx._getResult(thrown(live, seen), details);
  // The same text the old path produced: JSON.parse(JSON.stringify(...)) of a plain object.
  assert.deepEqual(plain(details.value), plain({ s: 'x', n: -0, nan: NaN, big: 1e21, t: true, nul: null, list: [1, null, 'z', { deep: [] }], inner: { k: 'v' }, ['__proto__']: 1 }));
  assert.ok(Object.hasOwn(details.value, '__proto__'), 'a key named __proto__ is a key, it does not become the prototype');
  assert.equal(seen.page, 0);
});

test('a worker throws an array: the holes and the undefined are null', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const details = {};
  ctx._getResult(thrown([1, , undefined, 'x'], seen), details);
  assert.deepEqual(plain(details), { value: [1, null, null, 'x'] });
});

test('a worker throws a primitive: as it was', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const as = value => { const details = {}; ctx._getResult({ throw: value }, details); return details; };
  assert.equal(as('text').value, 'text');
  assert.equal(as(5).value, 5);
  assert.equal(as(NaN).value, undefined, 'NaN is falsy: the old path did not serialize it either');
  assert.equal(as(Infinity).value, null);
  assert.equal(as(true).value, true);
  assert.equal(as(Symbol('s')).value, undefined);
  assert.throws(() => as(10n), /Object is not serializable/);
});

test('a symbol anywhere in the value makes the value undefined, as the replacer of the page-side helper does', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const details = {};
  ctx._getResult(thrown({ a: 1, b: Symbol('s') }, seen), details);
  assert.equal(details.value, undefined);
});

test('a cycle is not serializable, and nothing is read from the page while finding out', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const live = { a: 1 };
  live.self = live;
  const wrapped = wrap(live, seen);
  // The same debugger object stands for the same referent.
  wrapped.getOwnPropertyDescriptor = function (name) {
    const descriptor = Object.getOwnPropertyDescriptor(live, name);
    return { enumerable: true, value: name === 'self' ? wrapped : descriptor.value };
  };
  assert.throws(() => ctx._getResult({ throw: wrapped }, {}), /Object is not serializable/);
  assert.equal(seen.page, 0);
});

test('a function thrown, or an object of a proxy, describes nothing', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const details = {};
  ctx._getResult(thrown(() => 1, seen), details);
  assert.equal(details.value, undefined);
  const proxy = wrap({ a: 1 }, seen);
  proxy.isProxy = true;
  ctx._getResult({ throw: proxy }, details);
  assert.equal(details.value, undefined);
});

// A window serializes in the sandbox through an Xray; its stringify is the sandbox's own.
function windowContext(seen) {
  const ctx = workerContext(seen);
  ctx._serializationGlobalFactory = () => ({});
  ctx._serializationDebuggeeCache = {
    executeInGlobalWithBindings: (source, bindings) => ({ return: JSON.stringify(bindings.e.unsafeDereference()) }),
  };
  ctx._jsonStringifyObject = 'the stringify of the sandbox';
  return ctx;
}

const returned = (ctx, live, seen) => {
  ctx._remoteObjects.set('o1', wrap(live, seen));
  return plain(ctx.ensureSerializedToValue({ objectId: 'o1' }));
};

test('a worker RETURNS {a: 1, get b() {...}}: the getter is not run and the value describes a', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const result = returned(ctx, { a: 1, get b() { seen.page++; return 2; } }, seen);
  assert.equal(seen.page, 0, 'a getter the page wrote was run');
  assert.deepEqual(seen.evaluated, [], 'something was evaluated in the page');
  assert.deepEqual(result, { value: { a: 1 } });
});

test('a worker RETURNS an object with a toJSON of its own: it is not called, and as a function it is left out', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const result = returned(ctx, { a: 1, toJSON() { seen.page++; return 'shaped by the page'; } }, seen);
  assert.equal(seen.page, 0, 'the toJSON of the page was called');
  assert.deepEqual(result, { value: { a: 1 } });
});

test('a worker whose page replaced JSON.stringify, Object.keys and the descriptors is asked for none of them, returning or throwing', () => {
  const { page, calls } = pageWorker();
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen, page);
  assert.deepEqual(returned(ctx, { a: 1, nested: { list: [1, 2] } }, seen), { value: { a: 1, nested: { list: [1, 2] } } });
  assert.deepEqual(calls(), NO_CALLS, "the page worker's JSON or Object was used by a returned value");
  const details = {};
  ctx._getResult(thrown({ a: 1 }, seen), details);
  assert.deepEqual(plain(details), { value: { a: 1 } });
  assert.deepEqual(calls(), NO_CALLS, "the page worker's JSON or Object was used by a thrown value");
  assert.deepEqual(seen.evaluated, [], 'something was evaluated in the page worker');
});

for (const [where, makeContext] of [['a worker', workerContext], ['a window', windowContext]]) {
  test(`${where} returns a Date as its ISO string`, () => {
    const seen = { page: 0, evaluated: [] };
    const ctx = makeContext(seen);
    assert.deepEqual(returned(ctx, new Date(0), seen), { value: '1970-01-01T00:00:00.000Z' });
    assert.deepEqual(returned(ctx, { when: new Date(0), list: [new Date(86400000)] }, seen),
      { value: { when: '1970-01-01T00:00:00.000Z', list: ['1970-01-02T00:00:00.000Z'] } });
    assert.deepEqual(returned(ctx, new Date(NaN), seen), { value: null }, 'an invalid Date is null, as in JSON');
  });
}

test('a worker throws a Date: its ISO string, without a call of the page', () => {
  const seen = { page: 0, evaluated: [] };
  const ctx = workerContext(seen);
  const details = {};
  ctx._getResult(thrown(new Date(0), seen), details);
  assert.equal(details.value, '1970-01-01T00:00:00.000Z');
  assert.equal(seen.page, 0);
});
