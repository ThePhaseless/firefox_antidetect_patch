// Juggler reads the message and the stack of an error through the Debugger, and no getter the page wrote runs.
//
// A rejected evaluate (an exception, or a promise that rejected) told its text and stack with `e.message` and `e.stack` evaluated in
// the debuggee. A page that plants an accessor on Error.prototype.message or .stack (or on the error it throws) runs its getter on
// every one of them, and counts the reads. The rule now is the one of devtools' DevToolsUtils.getProperty: walk the object and its
// prototypes with getOwnPropertyDescriptor, take a data property's value, call an accessor only when its getter is native (it has no
// script) and is a DOM getter or the engine's Error.prototype.stack, never go through a proxy; a getter with a script is not
// called and its property is absent. An error without a message says the engine's name of it, then its class.
//
// The page below is a chain of fake Debugger.Objects (the error, Error.prototype, Object.prototype). The debuggee of the context
// can evaluate `e.message` and `e.stack` as the real engine would (any getter runs, and the planted ones count): the code must not
// ask. The real Runtime.js is loaded in a vm, as the other tests of the content do.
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

// What counts: the page's code that ran, a trap of a proxy that ran, a native getter that was called.
function counters() {
  return { page: 0, trap: 0, native: 0, evaluated: [] };
}

// A Debugger.Object that is a function (a getter).
class FakeFunction {
  constructor({ script, jitInfo = false, sameNative = () => false, call }) {
    this.callable = true;
    this.class = 'Function';
    this.script = script;
    this._jitInfo = jitInfo;
    this._sameNative = sameNative;
    this.call = call;
  }
  unwrap() { return this; }
  isNativeGetterWithJitInfo() { return this._jitInfo; }
  isSameNative(fn) { return this._sameNative(fn); }
}

// A Debugger.Object: its class, its own properties as descriptors, its prototype.
class FakeObject {
  constructor({ className = 'Object', own = {}, proto = null, isError = false, errorMessageName = undefined, isProxy = false, traps = null }) {
    this.class = className;
    this.own = own;
    this._proto = proto;
    this.isError = isError;
    this.errorMessageName = errorMessageName;
    this.isProxy = isProxy;
    this._traps = traps;
  }
  get proto() {
    if (this.isProxy)
      this._traps.trap++;
    return this._proto;
  }
  unwrap() { return this; }
  getOwnPropertyDescriptor(name) {
    if (this.isProxy)
      this._traps.trap++;
    return Object.hasOwn(this.own, name) ? this.own[name] : undefined;
  }
  unsafeDereference() { return {}; }
}

const data = value => ({ value });

// The getter the page wrote: it has a script, and it counts.
const planted = seen => ({
  get: new FakeFunction({ script: {}, call: () => { seen.page++; return { return: 'planted by the page' }; } }),
  set: undefined,
});

// What the engine would do for `e.<name>`: the first property on the chain, any getter called.
function evaluateRead(object, name) {
  for (let o = object; o; o = o._proto) {
    const descriptor = o.getOwnPropertyDescriptor(name);
    if (!descriptor)
      continue;
    return 'value' in descriptor ? descriptor.value : descriptor.get.call(object).return;
  }
  return undefined;
}

function load(seen) {
  const scope = { Debugger: function Debugger() {} };
  scope.Debugger.Object = FakeObject;
  vm.createContext(scope);
  // Node's Error has no `stack` accessor on its prototype; the engine's has one, a native getter, and the file captures it.
  vm.runInContext("Object.defineProperty(Error.prototype, 'stack', { get() { return 'native'; }, set(v) {}, configurable: true })", scope);
  vm.runInContext(SOURCE, scope);
  const stackGetter = vm.runInContext("Object.getOwnPropertyDescriptor(Error.prototype, 'stack').get", scope);
  const ExecutionContext = vm.runInContext('ExecutionContext', scope);
  const ctx = Object.create(ExecutionContext.prototype);
  ctx._debuggee = {
    makeDebuggeeValue: value => value,
    executeInGlobalWithBindings: (source, bindings) => {
      seen.evaluated.push(source);
      if (source === 'e.message')
        return { return: evaluateRead(bindings.e, 'message') };
      if (source === 'e.stack')
        return { return: evaluateRead(bindings.e, 'stack') };
      if (source === 'e instanceof Error')
        return { return: bindings.e.isError };
      throw new Error('unexpected evaluation: ' + source);
    },
  };
  ctx._serialize = value => ({ serialized: value });
  const runtime = Object.create(scope.Runtime.prototype);
  runtime._pendingPromises = new Map();
  // The engine's own Error.prototype.stack: native, no script, the one function of the allowlist.
  const nativeStack = (seen, stack = 'the native stack') => ({
    get: new FakeFunction({ script: undefined, sameNative: fn => fn === stackGetter, call: () => { seen.native++; return { return: stack }; } }),
    set: undefined,
  });
  return { ctx, runtime, nativeStack };
}

// Error.prototype and an error of `className`, as the page left them.
function pageWith(seen, { prototype, own = {}, className = 'TypeError', errorMessageName }) {
  const objectPrototype = new FakeObject({});
  const errorPrototype = new FakeObject({ className: 'Object', own: prototype, proto: objectPrototype });
  return new FakeObject({ className, own, proto: errorPrototype, isError: className !== 'DOMException', errorMessageName });
}

const details = object => JSON.parse(JSON.stringify(object));

test('a getter planted on Error.prototype.stack is not run: the stack is absent, the message is the error\'s own', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const error = pageWith(seen, { prototype: { message: data(''), stack: planted(seen) }, own: { message: data('boom') } });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0, 'a getter the page planted was run');
  assert.deepEqual(seen.evaluated, [], 'something was evaluated in the page');
  assert.deepEqual(details(out), { text: 'boom' });
});

test('getters planted on message and stack are not run: an error without a message says its engine name', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const error = pageWith(seen, { prototype: { message: planted(seen), stack: planted(seen) }, errorMessageName: 'JSMSG_BAD_REGEXP_FLAG' });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0, 'a getter the page planted was run');
  assert.deepEqual(details(out), { text: 'JSMSG_BAD_REGEXP_FLAG' });
});

test('an error with no message anywhere says its class', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const error = pageWith(seen, { prototype: { message: planted(seen) }, className: 'RangeError' });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0);
  assert.deepEqual(details(out), { text: 'RangeError' });
});

test('the engine\'s own Error.prototype.stack is called: the real stack comes through', () => {
  const seen = counters();
  const { ctx, nativeStack } = load(seen);
  const error = pageWith(seen, { prototype: { message: data(''), stack: nativeStack(seen) }, own: { message: data('boom') } });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0);
  assert.equal(seen.native, 1);
  assert.deepEqual(details(out), { text: 'boom', stack: 'the native stack' });
});

// The stack of an error is cut when it is read, by the principals of the reader (feature fingerprint/js-surface/stack-frames): a page
// does not read the world's frames. The client reads it through the Debugger, whose realm subsumes the stack principal of the world
// (StealthObserverPrincipals, js/src/vm/StealthStackPrincipal.h), so the string the native getter gives it still has the world's frames.
// Juggler hands that string over whole: it takes no line out and runs nothing of the page.
test("the client gets the world's own frame in the stack of an error its evaluate threw from a function the page called", () => {
  const seen = counters();
  const { ctx, nativeStack } = load(seen);
  const worldFrame = "clientWorldThrows@https://example.test/client_evaluate.js:1:34\n";
  const pageFrame = "pageCallsTheWorld@https://example.test/page_script.js:1:38\n";
  const topFrame = "@https://example.test/client_evaluate.js:1:1\n";
  const error = pageWith(seen, {
    prototype: { message: data(''), stack: nativeStack(seen, worldFrame + pageFrame + topFrame) },
    own: { message: data('thrown in the world') },
    className: 'Error',
  });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0);
  assert.equal(seen.native, 1);
  assert.deepEqual(seen.evaluated, [], 'something was evaluated in the page');
  const { text, stack } = details(out);
  assert.equal(text, 'thrown in the world');
  assert.ok(stack.includes('clientWorldThrows@https://example.test/client_evaluate.js'), "the world's frame is not in the stack the client gets: " + stack);
  assert.ok(stack.includes('pageCallsTheWorld@https://example.test/page_script.js'), "the page's frame is not in the stack the client gets: " + stack);
  assert.equal(stack, worldFrame + pageFrame + topFrame, 'the stack was changed on its way to the client');
});

test('a DOM getter (a native function with JitInfo) is the message of a DOMException', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const domMessage = {
    get: new FakeFunction({ script: undefined, jitInfo: true, call: () => { seen.native++; return { return: 'the DOM message' }; } }),
    set: undefined,
  };
  const error = pageWith(seen, { prototype: { message: domMessage }, className: 'DOMException' });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.page, 0);
  assert.deepEqual(details(out), { text: 'the DOM message' });
});

test('a native getter that is not a DOM getter nor the stack of the engine is not called', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const bound = {
    get: new FakeFunction({ script: undefined, call: () => { seen.native++; return { return: 'a bound function of the page' }; } }),
    set: undefined,
  };
  const error = pageWith(seen, { prototype: { message: bound }, className: 'EvalError' });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.native, 0, 'a native getter nobody vouches for was called');
  assert.deepEqual(details(out), { text: 'EvalError' });
});

test('a prototype that is a proxy is never asked: its traps do not run', () => {
  const seen = counters();
  const { ctx } = load(seen);
  const proxy = new FakeObject({ isProxy: true, traps: seen });
  const error = new FakeObject({ className: 'TypeError', isError: true, proto: proxy });
  const out = {};
  ctx._getResult({ throw: error }, out);
  assert.equal(seen.trap, 0, 'a proxy trap of the page ran');
  assert.deepEqual(details(out), { text: 'TypeError' });
});

test('in a window a thrown string or object that is not an error goes to the serialization sandbox, and nothing is read from it', () => {
  const seen = counters();
  const { ctx } = load(seen);
  ctx._serializationGlobalFactory = () => ({});
  const out = {};
  ctx._getResult({ throw: 'a string' }, out);
  assert.deepEqual(details(out), { value: { serialized: 'a string' } });
  const plain = new FakeObject({ own: { message: planted(seen) } });
  const outObject = {};
  ctx._getResult({ throw: plain }, outObject);
  assert.equal(seen.page, 0);
  assert.ok('value' in outObject && !('text' in outObject));
});

test('a rejected promise: the reason is read without running the getters of the page', async () => {
  const seen = counters();
  const { ctx, runtime } = load(seen);
  const reason = pageWith(seen, { prototype: { message: data(''), stack: planted(seen) }, own: { message: data('rejected') } });
  const out = {};
  const result = await runtime._awaitPromise(ctx, { promiseState: 'rejected', promiseReason: reason }, out);
  assert.equal(result.success, false);
  assert.equal(seen.page, 0, 'a getter the page planted was run');
  assert.deepEqual(seen.evaluated, []);
  assert.deepEqual(details(out), { text: 'rejected' });
});

test('a promise that rejects later: the reason is read without running the getters of the page', async () => {
  const seen = counters();
  const { ctx, runtime } = load(seen);
  const reason = pageWith(seen, { prototype: { message: data(''), stack: planted(seen) }, own: { message: data('later') } });
  const out = {};
  const pending = {
    promiseState: 'pending',
    promiseID: 'p-1',
    promiseReason: reason,
    unsafeDereference: () => ({ then: (fulfilled, rejected) => rejected() }),
  };
  const result = await runtime._awaitPromise(ctx, pending, out);
  assert.equal(result.success, false);
  assert.equal(seen.page, 0, 'a getter the page planted was run');
  assert.deepEqual(seen.evaluated, []);
  assert.deepEqual(details(out), { text: 'later' });
});

test('a promise rejected with a string has no text, as before', async () => {
  const seen = counters();
  const { ctx, runtime } = load(seen);
  const out = {};
  const result = await runtime._awaitPromise(ctx, { promiseState: 'rejected', promiseReason: 'no' }, out);
  assert.equal(result.success, false);
  assert.deepEqual(details(out), {});
});
