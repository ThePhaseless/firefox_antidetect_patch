/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";
// Note: this file should be loadabale with eval() into worker environment.
// Avoid Components.*, ChromeUtils and global const variables.

if (!this.Debugger) {
  // Worker has a Debugger defined already.
  const {addDebuggerToGlobal} = ChromeUtils.importESModule("moz-src:///devtools/platform/jsdebugger.sys.mjs");
  addDebuggerToGlobal(Components.utils.getGlobalForObject(globalThis));
}

// ⛔ AN ID NAMES ONE OBJECT FOR THE WHOLE SESSION, NOT FOR ONE PROCESS.
//
// Every other id Juggler hands out is a UUID (Helper.generateId); these were
// a counter, and this file is loaded once per content process and once per
// worker, so every process counted id-1, id-2... from the start. A page that
// moves to another process - a document served with
// Cross-Origin-Opener-Policy and Cross-Origin-Embedder-Policy and the one
// after it, measured 2026-10-24 - had its new worlds named exactly as the old
// ones, in the same order: the utility world was id-8 in both, and a client
// still holding the old id-8 and an object of it (id-10) was answered by the
// new id-8 with "Cannot find object with id = id-10". A context id or an
// object id from a process that is gone can now only be unknown, which the
// engine already answers as such ("Failed to find execution context",
// "Cannot find object"); it can no longer name something else, and an
// element handle kept across the move can no longer reach a different node.
//
// Math.random, not Services or crypto: this file must load in a worker too
// (see the note at the top), and two draws give about 80 bits, so two
// processes of one session never share a prefix.
let idPrefix = Math.random().toString(36).slice(2, 10) + Math.random().toString(36).slice(2, 10);
let lastId = 0;
function generateId() {
  return 'id-' + idPrefix + '-' + (++lastId);
}

// WHAT A REMOTE OBJECT IS IS READ FROM ITS INTERNAL CLASS, NEVER ASKED OF THE PAGE.
//
// `_createRemoteObject` used to ask `o instanceof Constructor` of the page's own global (the window, or in a worker the
// debuggee global itself). `instanceof` reads `Constructor[Symbol.hasInstance]`, and a page that redefines it
// (`Object.defineProperty(RegExp, Symbol.hasInstance, {value(v) { ... }})`) runs its code on every object that Juggler
// describes: one call for a RegExp, seventeen for an ordinary object, on every `evaluate` that returns one. Retail Firefox runs
// nothing of the page when a value is handed to a debugger. `Debugger.Object.prototype.class` is the name of the internal
// class (the JSClass of the referent, seen through a cross-compartment wrapper) and is read by the engine without running any
// code: a Map is 'Map', a subclass of RegExp is still 'RegExp', a RegExp of another realm is still 'RegExp'. That is the
// answer CDP gives too. ChromeUtils.getClassName(rawObj, true) would say the same for a window, but it needs the raw object
// and ChromeUtils does not exist in a worker (see the note at the top of the file); `.class` works in both.
//
// The names are the JSClass names. Every error type has a class of its own in the engine ('TypeError', not 'Error'), so each
// of them is listed; 'DOMException' is the one WebIDL class whose prototype chain reaches Error.prototype. 'DOMException' is
// the JSClass name: WebIDL.py:1150-1151 (an interface's getClassName() is its identifier), Codegen.py:767 and :781 (the class
// of the generated DOMJSClass is named interface.getClassName()), JSObject-inl.h:424-431 (GetObjectClassName, which
// DebuggerObject::getClassName uses: debugger/Object.cpp:1821-1830). An error of any other class the engine knows is also
// caught by `Debugger.Object.prototype.isError` (ErrorObject, seen through a cross-compartment wrapper).
const SUBTYPE_OF_INTERNAL_CLASS = new Map([
  ['RegExp', 'regexp'],
  ['Date', 'date'],
  ['Map', 'map'],
  ['Set', 'set'],
  ['WeakMap', 'weakmap'],
  ['WeakSet', 'weakset'],
  ['Promise', 'promise'],
  ...['Error', 'InternalError', 'AggregateError', 'EvalError', 'RangeError', 'ReferenceError', 'SuppressedError',
      'SyntaxError', 'TypeError', 'URIError', 'CompileError', 'LinkError', 'RuntimeError', 'SuspendError',
      'DOMException'].map(name => [name, 'error']),
  ...['Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array',
      'Float32Array', 'Float64Array'].map(name => [name, 'typedarray']),
]);

function subtypeOfDebuggerObject(debuggerObj) {
  return SUBTYPE_OF_INTERNAL_CLASS.get(debuggerObj.class) || (debuggerObj.isError ? 'error' : undefined);
}

// A thrown value is an error when it is an object of one of those classes; a string or a number thrown is not.
function isErrorValue(value) {
  return value instanceof Debugger.Object && subtypeOfDebuggerObject(value) === 'error';
}

// THE MESSAGE AND THE STACK OF AN ERROR ARE READ THROUGH THE DEBUGGER, NEVER EVALUATED IN THE PAGE.
//
// They were read with `e.message` and `e.stack` evaluated in the debuggee: a page that puts an accessor on Error.prototype.message
// or .stack (or on the error it throws) runs its getter on every rejected evaluate and counts the reads. The rule is the one
// of devtools' DevToolsUtils.getProperty (devtools/shared/DevToolsUtils.js:200-231) with its hasSafeGetter
// (devtools/shared/DevToolsUtils.js:316-349): walk the object and its prototypes with getOwnPropertyDescriptor (never through a
// proxy: isSafeDebuggerObject, :280-306, because `proto` and the descriptor of a proxy run its traps); a data property is its
// value; an accessor is called only when its getter is a native function with no script and is a DOM getter (it has JitInfo) or
// is the engine's Error.prototype.stack (the one entry of devtools' allowlist, eager-ecma-allowlist.js:181, that an error needs);
// a getter the page wrote has a script and is never called, its property is absent.
const ERROR_STACK_GETTER = (() => {
  const descriptor = Object.getOwnPropertyDescriptor(Error.prototype, 'stack');
  return descriptor && descriptor.get;
})();

function isSafeDebuggerObject(object) {
  let unwrapped;
  try {
    unwrapped = object.unwrap();
  } catch (e) {
    return false;
  }
  return !unwrapped || !unwrapped.isProxy;
}

function hasSafeGetter(descriptor) {
  try {
    let getter = descriptor.get;
    if (!getter)
      return false;
    for (let inner; (inner = getter.unwrap()) && inner !== getter; getter = inner);
    if (!getter.callable || getter.class !== 'Function' || getter.script !== undefined)
      return false;
    return getter.isNativeGetterWithJitInfo() || (!!ERROR_STACK_GETTER && getter.isSameNative(ERROR_STACK_GETTER));
  } catch (e) {
    return false;
  }
}

function readSafeProperty(object, name) {
  let o = object;
  while (o) {
    let descriptor;
    try {
      if (!isSafeDebuggerObject(o))
        return undefined;
      descriptor = o.getOwnPropertyDescriptor(name);
      if (!descriptor) {
        o = o.proto;
        continue;
      }
    } catch (e) {
      return undefined;
    }
    if ('value' in descriptor)
      return descriptor.value;
    if (!hasSafeGetter(descriptor))
      return undefined;
    try {
      return descriptor.get.call(object).return;
    } catch (e) {
      return undefined;
    }
  }
  return undefined;
}

// A string, or a primitive made one (String of a primitive runs no code); anything else, an object of the page, is absent.
function readSafeString(object, name) {
  const value = readSafeProperty(object, name);
  if (typeof value === 'string')
    return value;
  if (typeof value === 'number' || typeof value === 'boolean' || typeof value === 'bigint')
    return String(value);
  return undefined;
}

// A VALUE THAT A WORKER THROWS (NOT AN ERROR) OR RETURNS BY VALUE, DESCRIBED WITHOUT RUNNING THE PAGE.
//
// In a window it is serialized in the serialization sandbox (ExecutionContext._serialize), which sees the page's object through an
// Xray: an Xray does not expose an accessor property (XrayWrapper.cpp:330-338, getOwnPropertyFromTargetIfSafe: "Disallow accessor
// properties"), so no getter of the page runs there and the property is absent. A worker has no such global: the only one is the
// page's own, and JSON.stringify of the live object would run its getters (and its toJSON). There the object is walked through
// the Debugger with the rule above: its own enumerable properties, a data property is its value, an accessor only when it is a safe
// native getter (hasSafeGetter), otherwise absent; no proxy is entered; toJSON is not looked at. The result is what
// JSON.parse(JSON.stringify(value)) gives for plain data: strings, finite numbers (NaN and Infinity are null), booleans, null,
// arrays (a hole is null) and plain objects; a function or an undefined is left out (null in an array); a symbol anywhere makes the
// whole value undefined (as the replacer of _STEALTH_JSON_STRINGIFY_SRC does); a cycle, a bigint or a value too large is "not
// serializable". A Map or a RegExp is its own enumerable properties, so `{}`.
//
// A Date is its ISO string, as stock JSON gives it, from the native toISOString of THIS realm (the debugger's, captured at load
// before any page code) applied to the object: native code that runs no page code. An invalid Date is null, as in JSON. Accepted
// divergence: an object with a toJSON of its own shapes its JSON in stock; that method is page code, and calling it would run the
// page during automation's reads, so it is never called (a function-valued toJSON is a function, and is left out like any other).
const NATIVE_DATE_TO_ISO_STRING = Date.prototype.toISOString;
const DESCRIBE_MAX_DEPTH = 100;
const DESCRIBE_MAX_NODES = 100000;

function describeDebuggerValue(value) {
  const state = {nodes: 0, symbol: false, open: new Set()};
  const result = describeInto(value, state, 0);
  return state.symbol ? undefined : result;
}

function dateToIsoString(value) {
  try {
    return NATIVE_DATE_TO_ISO_STRING.call(value.unsafeDereference());
  } catch (e) {
    // RangeError: an invalid Date, which JSON writes as null.
    return null;
  }
}

function describeInto(value, state, depth) {
  switch (typeof value) {
    case 'string':
    case 'boolean':
      return value;
    case 'number':
      return Number.isFinite(value) ? (value === 0 ? 0 : value) : null;
    case 'symbol':
      state.symbol = true;
      return undefined;
    case 'bigint':
      throw new Error('Object is not serializable');
    case 'undefined':
      return undefined;
  }
  if (value === null)
    return null;
  if (!(value instanceof Debugger.Object))
    return undefined;
  if (value.callable)
    return undefined;
  if (++state.nodes > DESCRIBE_MAX_NODES || depth > DESCRIBE_MAX_DEPTH || state.open.has(value))
    throw new Error('Object is not serializable');
  let names;
  try {
    if (!isSafeDebuggerObject(value))
      return undefined;
    if (value.class === 'Date')
      return dateToIsoString(value);
    names = value.getOwnPropertyNames();
  } catch (e) {
    return undefined;
  }
  const isArray = value.class === 'Array';
  state.open.add(value);
  try {
    const own = new Map();
    for (const name of names) {
      let descriptor;
      try {
        descriptor = value.getOwnPropertyDescriptor(name);
      } catch (e) {
        continue;
      }
      if (!descriptor)
        continue;
      let member;
      if ('value' in descriptor) {
        member = descriptor.value;
      } else if (hasSafeGetter(descriptor)) {
        try {
          member = descriptor.get.call(value).return;
        } catch (e) {
          continue;
        }
      } else {
        continue;
      }
      if (name === 'length' && isArray) {
        own.set(name, member);
        continue;
      }
      if (descriptor.enumerable)
        own.set(name, member);
    }
    if (isArray) {
      const length = own.get('length');
      own.delete('length');
      if (typeof length !== 'number' || length > DESCRIBE_MAX_NODES)
        throw new Error('Object is not serializable');
      const array = [];
      for (let i = 0; i < length; i++) {
        const described = own.has(String(i)) ? describeInto(own.get(String(i)), state, depth + 1) : undefined;
        array.push(described === undefined ? null : described);
      }
      return array;
    }
    const object = {};
    for (const [name, member] of own) {
      const described = describeInto(member, state, depth + 1);
      if (described !== undefined)
        Object.defineProperty(object, name, {value: described, writable: true, enumerable: true, configurable: true});
    }
    return object;
  } finally {
    state.open.delete(value);
  }
}

// {text, stack} of a thrown or rejected value, only the parts that exist. An error without a readable message says the engine's
// name of it (errorMessageName), then its class, so the client still has a text. Not an object, or not an error and without a
// message of its own: no text, as before.
function errorDetails(thrown) {
  const details = {};
  if (!(thrown instanceof Debugger.Object))
    return details;
  let text = readSafeString(thrown, 'message');
  if (text === undefined && isErrorValue(thrown))
    text = thrown.errorMessageName || thrown.class;
  if (text !== undefined)
    details.text = text;
  const stack = readSafeString(thrown, 'stack');
  if (stack !== undefined)
    details.stack = stack;
  return details;
}

// Stealth: JSON stringify helper source, re-evaluated on debugger re-attach.
//
// (!) WE READ AND REWRITE THE DESCRIPTOR, NEVER THE PROPERTY. MEASURED, NOT
// ASSUMED. The previous version did:
//     const oldToJSON = Date.prototype?.toJSON;   // READ  -> calls the getter
//     Date.prototype.toJSON = undefined;          // WRITE -> calls the setter
//     ... Date.prototype.toJSON = oldToJSON;      // WRITE -> calls the setter
// If the PAGE has redefined `Date.prototype.toJSON` as an accessor, those three
// operations enter its code. The trap takes two lines:
//     Object.defineProperty(Date.prototype, 'toJSON', {get(){...}, set(v){...}})
// Measurement 2026-08-19: it records `get, set:undefined, set:function` for EVERY
// `evaluate` that returns a value and ZERO for one that does not serialize; six
// hits after the first, twelve after the second. It accumulates at every round.
//
// `getOwnPropertyDescriptor` does not invoke the getter and `defineProperty` does not
// invoke the setter, so none of the three operations touches the code of the
// page any more. The behaviour does not change: during serialization `toJSON` is
// a data property with value `undefined` as before, and at the end the original
// descriptor comes back identical, accessor included.
//
// The three natives are captured at the time of the `bind`, so a hook
// installed AFTER does not intercept them. Declared residue: a page that
// hooks `Object.defineProperty` BEFORE would still see us - it is a much
// more invasive hook, which breaks real sites, and it has not been measured.
// Every script Juggler runs through the debugger is named as ordinary eval code. Without a url of its own Mozilla names it
// "debugger eval code", and a page reads that name through Error.stack. A sourceURL the script carries still wins.
const _STEALTH_EVAL_OPTIONS = {url: 'eval code'};

const _STEALTH_JSON_STRINGIFY_SRC = `((stringify, getDesc, defProp, object) => {
  const EMPTY_DESC = {value: undefined, writable: true, enumerable: false, configurable: true};
  const dDate = getDesc(Date.prototype, 'toJSON');
  if (dDate)
    defProp(Date.prototype, 'toJSON', EMPTY_DESC);
  const dArray = getDesc(Array.prototype, 'toJSON');
  if (dArray)
    defProp(Array.prototype, 'toJSON', EMPTY_DESC);

  let hasSymbol = false;
  const result = stringify(object, (key, value) => {
    if (typeof value === 'symbol')
      hasSymbol = true;
    return value;
  });

  if (dDate)
    defProp(Date.prototype, 'toJSON', dDate);
  if (dArray)
    defProp(Array.prototype, 'toJSON', dArray);

  return hasSymbol ? undefined : result;
}).bind(null, JSON.stringify.bind(JSON), Object.getOwnPropertyDescriptor, Object.defineProperty)`;

const consoleLevelToProtocolType = {
  'dir': 'dir',
  'log': 'log',
  'debug': 'debug',
  'info': 'info',
  'error': 'error',
  'warn': 'warning',
  'dirxml': 'dirxml',
  'table': 'table',
  'trace': 'trace',
  'clear': 'clear',
  'group': 'startGroup',
  'groupCollapsed': 'startGroupCollapsed',
  'groupEnd': 'endGroup',
  'assert': 'assert',
  'profile': 'profile',
  'profileEnd': 'profileEnd',
  'count': 'count',
  'countReset': 'countReset',
  'time': null,
  'timeLog': 'timeLog',
  'timeEnd': 'timeEnd',
  'timeStamp': 'timeStamp',
};

const disallowedMessageCategories = new Set([
  'XPConnect JavaScript',
  'component javascript',
  'chrome javascript',
  'chrome registration',
  'XBL',
  'XBL Prototype Handler',
  'XBL Content Sink',
  'xbl javascript',
]);

class Runtime {
  constructor(isWorker = false) {
    this._debugger = new Debugger();
    // Stealth: skip Realm debug mode activation so the JS engine runs at full
    // speed (Ion JIT enabled, no slowPathOnNativeCall overhead). The Debugger
    // still tracks globals and executeInGlobal works — only the performance-
    // degrading debug instrumentation is skipped.
    this._debugger.stealthMode = true;
    this._pendingPromises = new Map();
    this._executionContexts = new Map();
    this._windowToExecutionContext = new Map();
    this._eventListeners = [];
    if (isWorker) {
      this._registerWorkerConsoleHandler();
    } else {
      this._registerConsoleServiceListener(Services);
      this._registerConsoleAPIListener(Services);
    }
    // We can't use event listener here to be compatible with Worker Global Context.
    // Use plain callbacks instead.
    this.events = {
      onConsoleMessage: createEvent(),
      onRuntimeError: createEvent(),
      onErrorFromWorker: createEvent(),
      onExecutionContextCreated: createEvent(),
      onExecutionContextDestroyed: createEvent(),
      onBindingCalled: createEvent(),
    };
  }

  executionContexts() {
    return [...this._executionContexts.values()];
  }

  async evaluate({executionContextId, expression, returnByValue}) {
    const executionContext = this.findExecutionContext(executionContextId);
    if (!executionContext)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    const exceptionDetails = {};
    let result = await executionContext.evaluateScript(expression, exceptionDetails);
    if (!result) {
      executionContext.throwIfItsWindowLeft();
      return {exceptionDetails};
    }
    if (returnByValue)
      result = executionContext.ensureSerializedToValue(result);
    return {result};
  }

  async callFunction({executionContextId, functionDeclaration, args, returnByValue}) {
    const executionContext = this.findExecutionContext(executionContextId);
    if (!executionContext)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    const exceptionDetails = {};
    let result = await executionContext.evaluateFunction(functionDeclaration, args, exceptionDetails);
    if (!result) {
      executionContext.throwIfItsWindowLeft();
      return {exceptionDetails};
    }
    if (returnByValue)
      result = executionContext.ensureSerializedToValue(result);
    return {result};
  }

  async getObjectProperties({executionContextId, objectId}) {
    const executionContext = this.findExecutionContext(executionContextId);
    if (!executionContext)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    return {properties: executionContext.getObjectProperties(objectId)};
  }

  async disposeObject({executionContextId, objectId}) {
    const executionContext = this.findExecutionContext(executionContextId);
    if (!executionContext)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    return executionContext.disposeObject(objectId);
  }

  _registerConsoleServiceListener(Services) {
    const Ci = Components.interfaces;
    const consoleServiceListener = {
      QueryInterface: ChromeUtils.generateQI([Ci.nsIConsoleListener]),

      observe: message => {
        if (!(message instanceof Ci.nsIScriptError) || !message.outerWindowID ||
            !message.category || disallowedMessageCategories.has(message.category)) {
          return;
        }
        const errorWindow = Services.wm.getOuterWindowWithId(message.outerWindowID);
        // Note: error locations are one-based, while console locations are zero-based in
        // Firefox.  We want to report all of them as zero-based.  Newer Playwright
        // clients read `pageError.location.url` strictly and crash when location
        // is undefined (issue #13).
        const errorLocation = {
          lineNumber: message.lineNumber - 1,
          columnNumber: message.columnNumber - 1,
          url: message.sourceName,
        };
        if (message.category === 'Web Worker' && message.logLevel === Ci.nsIConsoleMessage.error) {
          emitEvent(this.events.onErrorFromWorker, errorWindow, message.message, '' + message.stack, errorLocation);
          return;
        }
        const executionContext = this._windowToExecutionContext.get(errorWindow);
        if (!executionContext) {
          return;
        }
        const typeNames = {
          [Ci.nsIConsoleMessage.debug]: 'debug',
          [Ci.nsIConsoleMessage.info]: 'info',
          [Ci.nsIConsoleMessage.warn]: 'warn',
          [Ci.nsIConsoleMessage.error]: 'error',
        };
        if (!message.hasException) {
          emitEvent(this.events.onConsoleMessage, {
            args: [{
              value: message.message,
            }],
            type: typeNames[message.logLevel],
            executionContextId: executionContext.id(),
            location: {
              lineNumber: message.lineNumber,
              columnNumber: message.columnNumber,
              url: message.sourceName,
            },
          });
        } else {
          emitEvent(this.events.onRuntimeError, {
            executionContext,
            message: message.errorMessage,
            stack: message.stack ? message.stack.toString() : '',
            location: errorLocation,
          });
        }
      },
    };
    Services.console.registerListener(consoleServiceListener);
    this._eventListeners.push(() => Services.console.unregisterListener(consoleServiceListener));
  }

  _registerConsoleAPIListener(Services) {
    const Ci = Components.interfaces;
    const Cc = Components.classes;
    const ConsoleAPIStorage = Cc["@mozilla.org/consoleAPI-storage;1"].getService(Ci.nsIConsoleAPIStorage);
    const onMessage = ({ wrappedJSObject }) => {
      const executionContext = Array.from(this._executionContexts.values()).find(context => {
        // There is no easy way to determine isolated world context and we normally don't write
        // objects to console from utility worlds so we always return main world context here.
        if (context._isIsolatedWorldContext())
          return false;
        const domWindow = context._domWindow;
        try {
          // `windowGlobalChild` might be dead already; accessing it will throw an error, message in a console,
          // and infinite recursion.
          return domWindow && domWindow.windowGlobalChild.innerWindowId === wrappedJSObject.innerID;
        } catch (e) {
          return false;
        }
      });
      if (!executionContext)
        return;
      this._onConsoleMessage(executionContext, wrappedJSObject);
    }
    ConsoleAPIStorage.addLogEventListener(
      onMessage,
      Cc["@mozilla.org/systemprincipal;1"].createInstance(Ci.nsIPrincipal)
    );
    this._eventListeners.push(() => ConsoleAPIStorage.removeLogEventListener(onMessage));
  }

  _registerWorkerConsoleHandler() {
    setConsoleEventHandler(message => {
      const executionContext = Array.from(this._executionContexts.values())[0];
      this._onConsoleMessage(executionContext, message);
    });
    this._eventListeners.push(() => setConsoleEventHandler(null));
  }

  _onConsoleMessage(executionContext, message) {
    const type = consoleLevelToProtocolType[message.level];
    if (!type)
      return;
    const args = message.arguments.map(arg => executionContext.rawValueToRemoteObject(arg));
    emitEvent(this.events.onConsoleMessage, {
      args,
      type,
      executionContextId: executionContext.id(),
      location: {
        lineNumber: message.lineNumber - 1,
        columnNumber: message.columnNumber - 1,
        url: message.filename,
      },
    });
  }

  // A runtime that is disposed keeps nothing of the documents it served: its contexts hold their windows (and
  // their remote objects hold the page's objects), and the debugger holds its debuggees until it is told otherwise.
  dispose() {
    let failure = null;
    // Every listener is removed, even when one refuses: each of them holds this runtime, and with it the contexts.
    for (const tearDown of this._eventListeners) {
      try {
        tearDown.call(null);
      } catch (e) {
        failure = failure || { error: e };
      }
    }
    try {
      this._eventListeners = [];
      for (const context of [...this._executionContexts.values()]) {
        try {
          this.destroyExecutionContext(context);
        } catch (e) {
          dump('Runtime.dispose: a context failed to be destroyed: ' + e.message + '\n');
        }
      }
      this._executionContexts.clear();
      this._windowToExecutionContext.clear();
      this._pendingPromises.clear();
      this._debugger.removeAllDebuggees();
    } finally {
      if (failure)
        throw failure.error;
    }
  }

  async _awaitPromise(executionContext, obj, exceptionDetails = {}) {
    if (obj.promiseState === 'fulfilled')
      return {success: true, obj: obj.promiseValue};
    if (obj.promiseState === 'rejected') {
      Object.assign(exceptionDetails, errorDetails(obj.promiseReason));
      return {success: false, obj: null};
    }
    // Stealth: onPromiseSettled requires Realm::isDebuggee() which we skip in
    // stealth mode. Track settlement via .then() on the content promise instead.
    // Also register in _pendingPromises so destroyExecutionContext can reject
    // if the page navigates before the promise settles (prevents hang).
    let resolve, reject;
    const promise = new Promise((a, b) => { resolve = a; reject = b; });
    const promiseID = obj.promiseID || generateId();
    this._pendingPromises.set(promiseID, {resolve: null, reject, executionContext, exceptionDetails});

    const rawPromise = obj.unsafeDereference();
    // NO `Cu.waiveXrays` HERE, AND THAT IS THE DIFFERENCE BETWEEN A NATIVE `then` AND
    // THE PAGE'S ONE.
    //
    // There used to be `Cu.waiveXrays(rawPromise).then(...)` here. The waiver removes the Xray,
    // so `.then` was resolved on the REAL prototype chain of the site: if
    // a page replaces `Promise.prototype.then`, its code was
    // run and could COUNT. Measured on 2026-08-23 with
    // an observable-crossings gate: an asynchronous `page.evaluate`
    // set off the trap **1 time out of 1**, and it was the only
    // crossing left in the whole flow.
    //
    // Without the waiver, `rawPromise` stays behind the Xray and `.then` resolves to the
    // NATIVE method, which the site cannot divert. The behaviour does not change:
    // `Promise.prototype.then` works on the internal slot, not on the prototype.
    // Verified on 7 cases - value, delay, object, already resolved promise,
    // chain of awaits, fetch, and the REJECTION with the message intact - 7 out of 7, and the
    // gate goes back to zero crossings.
    rawPromise.then(
      () => {
        this._pendingPromises.delete(promiseID);
        resolve({success: true, obj: obj.promiseValue});
      },
      () => {
        this._pendingPromises.delete(promiseID);
        try {
          Object.assign(exceptionDetails, errorDetails(obj.promiseReason));
        } catch(e) {}
        resolve({success: false, obj: null});
      }
    );
    return await promise;
  }

  // completeWorld adds to the context's global what it needs before the client's first code: ExecutionContext._completeWorld.
  createExecutionContext(domWindow, contextGlobal, auxData, serializationGlobal, completeWorld) {
    // Note: domWindow is null for workers.
    const context = new ExecutionContext(this, domWindow, contextGlobal, auxData, serializationGlobal, completeWorld);
    this._executionContexts.set(context._id, context);
    if (domWindow)
      this._windowToExecutionContext.set(domWindow, context);
    emitEvent(this.events.onExecutionContextCreated, context);
    return context;
  }

  findExecutionContext(executionContextId) {
    const executionContext = this._executionContexts.get(executionContextId);
    if (!executionContext)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    return executionContext;
  }

  destroyExecutionContext(destroyedContext) {
    for (const [promiseID, {reject, executionContext}] of this._pendingPromises) {
      if (executionContext === destroyedContext) {
        reject(new Error('Execution context was destroyed!'));
        this._pendingPromises.delete(promiseID);
      }
    }
    // The debuggee is removed by the Debugger.Object that addDebuggee gave, not by the global it was given. The
    // global of the page's own world is its WindowProxy, and a WindowProxy follows the frame: once the frame has
    // gone to another process (an iframe of another site) the proxy here is a remote one, no longer a global object,
    // and `removeDebuggee(proxy)` throws "argument is not a global object" while the debuggee stays registered. The
    // throw stopped everything that destroyed the frame's contexts: the commit of the document that replaces the
    // page the frame was in (the navigation to the same address, whose document stays in this process, then never
    // told its document: it neither committed nor aborted) and the detach of the frame.
    this._debugger.removeDebuggee(destroyedContext._debuggee);
    if (destroyedContext._serializationGlobal)
      this._debugger.removeDebuggee(destroyedContext._serializationGlobal);
    this._executionContexts.delete(destroyedContext._id);
    if (destroyedContext._domWindow)
      this._windowToExecutionContext.delete(destroyedContext._domWindow);
    emitEvent(this.events.onExecutionContextDestroyed, destroyedContext);
  }
}

class ExecutionContext {
  constructor(runtime, domWindow, contextGlobal, auxData, serializationGlobal, completeWorld) {
    this._runtime = runtime;
    this._pendingCompletion = completeWorld || null;
    this._domWindow = domWindow;
    this._contextGlobal = contextGlobal;
    this._debuggee = runtime._debugger.addDebuggee(contextGlobal);
    // (!) WHERE WE SERIALIZE IS A DECISION, NOT A DETAIL.
    //
    // The return value of `evaluate` used to be serialized IN THE REALM OF THE
    // PAGE, and `JSON.stringify` reads `toJSON` on every value it touches: if the
    // site has put an accessor on `Object.prototype.toJSON`, those reads
    // are its own and it can COUNT them. Measured on 2026-08-23 on a normal flow:
    // click, `page.title()`, `page.content()`, the locators and an `evaluate` that
    // returns a number make **zero** crossings; an `evaluate` that returns
    // `{a:1, b:[1,2,3]}` makes **six** on `toJSON` plus **two** on
    // `Object.defineProperty`. They were the only observable crossing of the
    // whole flow.
    //
    // The two `defineProperty` were already a DECLARED residue in the comment of
    // `_STEALTH_JSON_STRINGIFY_SRC` ("a page that hooks Object.defineProperty
    // BEFORE would still see us - it has not been measured"). Now it is measured.
    //
    // The remedy is not to move `evaluate`: it is to serialize in a global that
    // is NOT the site's. From there an object of the page is read through
    // an Xray, which does not expose the prototype chain, so
    // `Object.prototype.toJSON` of the site does not exist for the one who serializes and the
    // getter does not fire. `wantXrays` here is not a choice: it is the mechanism.
    //
    // In the workers `serializationGlobal` is absent and we fall back on the global of the
    // context, which in the workers is already the only one there is.
    // (!) IT IS BUILT AT THE FIRST SERIALIZATION, NOT AT EVERY FRAME.
    //
    // Before, the global arrived already built, because it was an ARGUMENT: so
    // one more sandbox was born for every frame of every document, even where
    // nobody ever serialized anything. On a page with fifty iframes that is
    // fifty globals paid for nothing. Now a FACTORY arrives and it is called
    // at the first real use.
    //
    // `_ensureJsonStringify` was already lazy for a different and narrower
    // reason - not to touch the intrinsics before the first script of the page -
    // but the sandbox under it was not, so half of the cost remained.
    // (!) IT IS ALWAYS A FACTORY, never an already built global. The first draft
    // accepted both and told them apart with `typeof === 'function'`: a
    // parameter that means two different things depending on the type is exactly
    // what this project has already paid for once - `push_range` that
    // returned one or three tokens without saying so - and sooner or later someone reads it
    // the other way round. The workers pass none and fall back on their own
    // global, which there is the only one that exists.
    this._serializationGlobalFactory = serializationGlobal || null;
    this._serializationGlobal = null;
    this._serializationDebuggeeCache = null;
    this._remoteObjects = new Map();
    this._id = generateId();
    this._auxData = auxData;
    // STEALTHFOX: do NOT run any code in the page realm before the page's own
    // scripts. Building this JSON-stringify helper eagerly would touch page-realm
    // intrinsics (JSON / Date.prototype / Array.prototype) before the first page
    // script, an observable difference from a never-automated page. It is only
    // needed at serialization time (always post-page); build it lazily on first use.
    this._jsonStringifyObject = null;
  }

  // The global this context runs in: the page's window for the main world, a sandbox for every other.
  contextGlobal() {
    return this._contextGlobal;
  }

  // The debuggee of the serialization, resolved at first use. In the workers there is
  // no factory and we fall back on the global of the context, which there is the only
  // one that exists.
  _serializer() {
    if (!this._serializationDebuggeeCache) {
      const global = this._serializationGlobalFactory
          ? this._serializationGlobalFactory()
          : null;
      if (global) {
        this._serializationGlobal = global;
        this._serializationDebuggeeCache =
            this._runtime._debugger.addDebuggee(global);
      } else {
        this._serializationDebuggeeCache = this._debuggee;
      }
    }
    return this._serializationDebuggeeCache;
  }

  // Window only. It evaluates `JSON.stringify.bind(JSON)`, `Object.getOwnPropertyDescriptor` and `Object.defineProperty` in the serializer
  // global; in a window that is the sandbox, whose JSON and Object are its own. A worker has no such global (the serializer would be
  // the page worker's, whose JSON and Object the page may have replaced), so a worker never gets here: _serialize describes the value
  // through the Debugger.
  _ensureJsonStringify() {
    if (!this._serializationGlobalFactory)
      throw new Error('a worker does not serialize in the page');
    if (!this._jsonStringifyObject)
      this._jsonStringifyObject = this._serializer().executeInGlobal(_STEALTH_JSON_STRINGIFY_SRC, _STEALTH_EVAL_OPTIONS).return;
    return this._jsonStringifyObject;
  }

  id() {
    return this._id;
  }

  auxData() {
    return this._auxData;
  }

  _isIsolatedWorldContext() {
    return !!this._auxData.name;
  }

  // An evaluation that raised in a world whose window has since left (the iframe was removed, or went to another
  // process) did not raise in the page: the engine's own read of the window found a cross-origin proxy or a closed
  // window ("Permission denied to access property "document" on cross-origin object", the first thing the injected
  // script reads of its window). That is not an exception of the page, to be returned as one: it is the context being
  // destroyed, the answer of every other command aimed at a context that went. The check runs only after an
  // exception, so a successful evaluation costs nothing and the page sees nothing of it.
  throwIfItsWindowLeft() {
    if (this._windowLeft())
      throw new Error('Execution context was destroyed!');
  }

  _windowLeft() {
    const window = this._domWindow;
    if (!window)
      return false;
    try {
      if (Cu.isRemoteProxy(window) || Cu.isDeadWrapper(window) || window.closed)
        return true;
      return !window.document;
    } catch (e) {
      return true;
    }
  }

  // What the world's global still lacks is added here, once, right before the first code of the client in it: a page
  // reads the time between the response and DOMContentLoaded, and nothing of the client runs at the birth of a document
  // nobody asks about. A step that raises in a world whose window has left is that context destroyed, as an evaluation.
  _completeWorld() {
    if (!this._pendingCompletion)
      return;
    try {
      this._pendingCompletion();
    } catch (e) {
      this.throwIfItsWindowLeft();
      throw e;
    }
    this._pendingCompletion = null;
  }

  async evaluateScript(script, exceptionDetails = {}) {
    this._completeWorld();

    // Stealth: skip user gesture activation so content can't detect automation
    // via navigator.userActivation.isActive/hasBeenActive after evaluate.
    // Set zoom.stealth.juggler.user_gesture_in_evaluate=true to restore
    // original behavior (required for popups/fullscreen/autoplay via evaluate).
    let allowUserGesture = false;
    try { allowUserGesture = Services.prefs.getBoolPref("zoom.stealth.juggler.user_gesture_in_evaluate", false); } catch(e) {}
    const userInputHelper = (allowUserGesture && this._domWindow) ? this._domWindow.windowUtils.setHandlingUserInput(true) : null;
    if (allowUserGesture && this._domWindow && this._domWindow.document)
      this._domWindow.document.notifyUserGestureActivation();

    let {success, obj} = this._getResult(this._debuggee.executeInGlobal(script, _STEALTH_EVAL_OPTIONS), exceptionDetails);
    userInputHelper && userInputHelper.destruct();
    if (!success)
      return null;
    if (obj && obj.isPromise) {
      const awaitResult = await this._runtime._awaitPromise(this, obj, exceptionDetails);
      if (!awaitResult.success)
        return null;
      obj = awaitResult.obj;
    }
    return this._createRemoteObject(obj);
  }

  evaluateScriptSafely(script) {
    // A client declares a world with an empty init script, on every document: there is nothing of it to run.
    if (!script)
      return;
    try {
      this._completeWorld();
      this._debuggee.executeInGlobal(script, _STEALTH_EVAL_OPTIONS);
    } catch (e) {
      dump(`WARNING: ${e.message}\n${e.stack}\n`);
    }
  }

  async evaluateFunction(functionText, args, exceptionDetails = {}) {
    this._completeWorld();
    const funEvaluation = this._getResult(this._debuggee.executeInGlobal('(' + functionText + ')', _STEALTH_EVAL_OPTIONS), exceptionDetails);
    if (!funEvaluation.success)
      return null;
    if (!funEvaluation.obj.callable)
      throw new Error('functionText does not evaluate to a function!');
    args = args.map(arg => {
      if (arg.objectId) {
        if (!this._remoteObjects.has(arg.objectId))
          throw new Error('Cannot find object with id = ' + arg.objectId);
        return this._remoteObjects.get(arg.objectId);
      }
      switch (arg.unserializableValue) {
        case 'Infinity': return Infinity;
        case '-Infinity': return -Infinity;
        case '-0': return -0;
        case 'NaN': return NaN;
        default: return this._toDebugger(arg.value);
      }
    });
    // Stealth: same gate as evaluateScript (see comment above).
    let allowUserGesture2 = false;
    try { allowUserGesture2 = Services.prefs.getBoolPref("zoom.stealth.juggler.user_gesture_in_evaluate", false); } catch(e) {}
    const userInputHelper = (allowUserGesture2 && this._domWindow) ? this._domWindow.windowUtils.setHandlingUserInput(true) : null;
    if (allowUserGesture2 && this._domWindow && this._domWindow.document)
      this._domWindow.document.notifyUserGestureActivation();
    let {success, obj} = this._getResult(funEvaluation.obj.apply(null, args), exceptionDetails);
    userInputHelper && userInputHelper.destruct();
    if (!success)
      return null;
    if (obj && obj.isPromise) {
      const awaitResult = await this._runtime._awaitPromise(this, obj, exceptionDetails);
      if (!awaitResult.success)
        return null;
      obj = awaitResult.obj;
    }
    return this._createRemoteObject(obj);
  }

  addBinding(name, script) {
    // Before the binding's own name, so that the global's names keep their order.
    this._completeWorld();
    Cu.exportFunction((...args) => {
      let payload = args[0];
      // A FUNCTION IS NOT A MESSAGE: it is the page-side end of the binding, which the script of the binding hands over so
      // that the client can answer a call later without a name on the page's window. It is kept as an object of this
      // context (the client calls it with Runtime.callFunction and the objectId) and the event carries only its id.
      // Anything else is the message, as before.
      if (typeof payload === 'function')
        payload = { bindingEnd: this.rawValueToRemoteObject(payload).objectId };
      emitEvent(this._runtime.events.onBindingCalled, {
        executionContextId: this._id,
        name,
        payload,
      });
    }, this._contextGlobal, {
      defineAs: name,
    });
    // STEALTHFOX: not enumerable.
    //
    // exportFunction creates the property ENUMERABLE, so it ended up inside
    // for..in and Object.keys(window): the cheapest scan a site can
    // do. What passes here is the internal TRANSPORT of Playwright, not the name
    // the user has chosen (that one is created by the controller injected on the
    // JavaScript side), so hiding it does not change any API.
    //
    // It stays visible to getOwnPropertyNames, and it cannot be otherwise: the
    // page must be able to call it. Measured on 2026-08-24: a normal launch
    // never gets here, only whoever calls expose_function does.
    // (!) WITHOUT THE XRAY. The first draft read the descriptor from the wrapped
    // global, and the Xray does not let the underlying property be touched: measured,
    // the controller became non-enumerable (that one is defined by the injected JS,
    // on the content side) and the channel stayed inside Object.keys.
    // The waiver is needed to operate on the real object, and holds only here: the
    // property we have just created ourselves, it is not the site's.
    try {
      const bare = Cu.waiveXrays(this._contextGlobal);
      const descr = Object.getOwnPropertyDescriptor(bare, name);
      if (descr && descr.enumerable) {
        descr.enumerable = false;
        Object.defineProperty(bare, name, descr);
      }
    } catch (e) {}
    this.evaluateScriptSafely(script);
  }

  unsafeObject(objectId) {
    if (!this._remoteObjects.has(objectId))
      return;
    return { object: this._remoteObjects.get(objectId).unsafeDereference() };
  }

  rawValueToRemoteObject(rawValue) {

    const debuggerObj = this._debuggee.makeDebuggeeValue(rawValue);
    return this._createRemoteObject(debuggerObj);
  }

  _createRemoteObject(debuggerObj) {
    if (debuggerObj instanceof Debugger.Object) {
      const objectId = generateId();
      this._remoteObjects.set(objectId, debuggerObj);
      const rawObj = debuggerObj.unsafeDereference();
      const type = typeof rawObj;
      let subtype = undefined;
      if (debuggerObj.isProxy)
        subtype = 'proxy';
      else if (Array.isArray(rawObj))
        subtype = 'array';
      else if (Object.is(rawObj, null))
        subtype = 'null';
      else if (typeof Node !== 'undefined' && Node.isInstance(rawObj))
        subtype = 'node';
      else
        subtype = subtypeOfDebuggerObject(debuggerObj);
      return {objectId, type, subtype};
    }
    if (typeof debuggerObj === 'symbol') {
      const objectId = generateId();
      this._remoteObjects.set(objectId, debuggerObj);
      return {objectId, type: 'symbol'};
    }

    let unserializableValue = undefined;
    if (Object.is(debuggerObj, NaN))
      unserializableValue = 'NaN';
    else if (Object.is(debuggerObj, -0))
      unserializableValue = '-0';
    else if (Object.is(debuggerObj, Infinity))
      unserializableValue = 'Infinity';
    else if (Object.is(debuggerObj, -Infinity))
      unserializableValue = '-Infinity';
    return unserializableValue ? {unserializableValue} : {value: debuggerObj};
  }

  ensureSerializedToValue(protocolObject) {
    if (!protocolObject.objectId)
      return protocolObject;
    const obj = this._remoteObjects.get(protocolObject.objectId);
    this._remoteObjects.delete(protocolObject.objectId);
    return {value: this._serialize(obj)};
  }

  _toDebugger(obj) {
    if (typeof obj !== 'object')
      return obj;
    if (obj === null)
      return obj;
    const properties = {};
    for (let [key, value] of Object.entries(obj)) {
      properties[key] = {
        configurable: true,
        writable: true,
        enumerable: true,
        value: this._toDebugger(value),
      };
    }
    const baseObject = Array.isArray(obj) ? '([])' : '({})';
    const debuggerObj = this._debuggee.executeInGlobal(baseObject, _STEALTH_EVAL_OPTIONS).return;
    debuggerObj.defineProperties(properties);
    return debuggerObj;
  }

  _serialize(obj) {
    // A worker: no JSON.stringify on the live object, no evaluation in the page worker; see describeDebuggerValue.
    if (!this._serializationGlobalFactory)
      return describeDebuggerValue(obj);
    const result = this._serializer().executeInGlobalWithBindings('stringify(e)', {e: obj, stringify: this._ensureJsonStringify()}, {..._STEALTH_EVAL_OPTIONS, useInnerBindings: true});
    if (result.throw)
      throw new Error('Object is not serializable');
    return result.return === undefined ? undefined : JSON.parse(result.return);
  }

  disposeObject(objectId) {
    this._remoteObjects.delete(objectId);
  }

  getObjectProperties(objectId) {
    if (!this._remoteObjects.has(objectId))
      throw new Error('Cannot find object with id = ' + arg.objectId);
    const result = [];
    for (let obj = this._remoteObjects.get(objectId); obj; obj = obj.proto) {
      for (const propertyName of obj.getOwnPropertyNames()) {
        const descriptor = obj.getOwnPropertyDescriptor(propertyName);
        if (!descriptor.enumerable)
          continue;
        result.push({
          name: propertyName,
          value: this._createRemoteObject(descriptor.value),
        });
      }
    }
    return result;
  }

  _getResult(completionValue, exceptionDetails = {}) {
    if (!completionValue)
      throw new Error('evaluation terminated');
    if (completionValue.throw) {
      if (isErrorValue(completionValue.throw)) {
        Object.assign(exceptionDetails, errorDetails(completionValue.throw));
      } else {
        exceptionDetails.value = this._serialize(completionValue.throw);
      }
      return {success: false, obj: null};
    }
    return {success: true, obj: completionValue.return};
  }
}

const listenersSymbol = Symbol('listeners');

function createEvent() {
  const listeners = new Set();
  const subscribeFunction = listener => {
    listeners.add(listener);
    return () => listeners.delete(listener);
  }
  subscribeFunction[listenersSymbol] = listeners;
  return subscribeFunction;
}

function emitEvent(event, ...args) {
  let listeners = event[listenersSymbol];
  if (!listeners || !listeners.size)
    return;
  listeners = new Set(listeners);
  for (const listener of listeners)
    listener.call(null, ...args);
}

// Export Runtime to global.
globalThis.Runtime = Runtime;
