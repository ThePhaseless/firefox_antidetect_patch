// The engine (Gecko) side of the Juggler parent-process code, for every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs.
//
// Rule of this file: a fake models what the ENGINE does, with the source cited, and never releases something the
// product code would have to release. Where the engine behaviour is not read from source it says so. The product
// files themselves (TargetRegistry.js, NetworkObserver.js, ContentMux.js, SimpleChannel.js, Helper.js,
// GoneContexts.js, SessionRoute.js, TrrPrefs.js, StealthCursor.js) are loaded unchanged, as the other tests of this
// folder load them (vm, `export ` stripped).

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import zlib from 'node:zlib';
import { fileURLToPath } from 'node:url';
import { giveTheEngine } from './_exit_reflex.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const JUGGLER_ROOT = path.join(HERE, '..');

// The loader of the model tests (the_context_list_matches_the_registry.test.mjs): the file as a script in its own
// context, `export ` removed, the names asked for handed back.
export function load(file, scope, names) {
  const source = fs.readFileSync(path.join(JUGGLER_ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope, { filename: file });
  return scope.__names;
}

export const Cr = {
  NS_OK: 0,
  NS_BINDING_ABORTED: 0x804b0002,
  NS_ERROR_FAILURE: 0x80004005,
  NS_ERROR_NET_RESET: 0x804b0014,
};

// ---------------------------------------------------------------------------------------------------------------
// Plain event plumbing.

// toolkit/modules/EventEmitter.sys.mjs: listeners get the event name first; Helper.on() drops it.
export class EventEmitter {
  constructor() { this._listeners = new Map(); }
  on(event, listener) {
    if (!this._listeners.has(event))
      this._listeners.set(event, []);
    this._listeners.get(event).push(listener);
  }
  off(event, listener) {
    const list = this._listeners.get(event);
    if (!list)
      return;
    const index = list.indexOf(listener);
    if (index >= 0)
      list.splice(index, 1);
  }
  once(event, listener) {
    const wrapper = (...args) => { this.off(event, wrapper); listener(...args); };
    this.on(event, wrapper);
  }
  emit(event, ...args) {
    for (const listener of [...(this._listeners.get(event) || [])])
      listener(event, ...args);
  }
}

// A DOM EventTarget: the tab container, the <browser>, the chrome window.
export class FakeEventTarget {
  constructor() { this._listeners = new Map(); }
  addEventListener(type, listener) {
    if (!this._listeners.has(type))
      this._listeners.set(type, []);
    this._listeners.get(type).push(listener);
  }
  removeEventListener(type, listener) {
    const list = this._listeners.get(type);
    if (!list)
      return;
    const index = list.indexOf(listener);
    if (index >= 0)
      list.splice(index, 1);
  }
  dispatch(type, event) {
    for (const listener of [...(this._listeners.get(type) || [])])
      listener(event);
  }
}

// An XPCOM interface as `instanceof` and `iid.equals(...)` see it.
function iface(name, constants = {}) {
  const klass = class { QueryInterface() { return this; } };
  Object.defineProperty(klass, 'name', { value: name });
  klass.equals = other => other === klass;
  return Object.assign(klass, constants);
}

// ---------------------------------------------------------------------------------------------------------------
// The engine's services.

// IOUtils and PathUtils (dom/chrome-webidl/IOUtils.webidl, PathUtils.webidl), over real files in a folder of its own: every call
// is asynchronous, as in the engine (a thread of its own does the work), so what the product holds in the JS heap
// while a write is under way is what it holds in the engine. The semantics that matter to the bodies are the engine's:
// write() never creates the parent folder, mode "append" refuses to create the file ("appendOrCreate" does), remove() of a
// folder needs `recursive`, remove() of an absent path is silent unless ignoreAbsent is false (it defaults to true),
// makeDirectory() creates the ancestors. `hooks.<name>(realCall, ...args)` lets a test replace one call (a write that never resolves,
// a remove that is slow).
const scratchFolders = new Set();
process.on('exit', () => {
  for (const folder of scratchFolders)
    fs.rmSync(folder, { recursive: true, force: true });
});

export function fakeIO() {
  const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'juggler-engine-profile-'));
  scratchFolders.add(profile);
  const hooks = {};
  const calls = [];
  let pending = 0;
  const notFound = p => Object.assign(new Error(`NotFoundError: ${p}`), { name: 'NotFoundError' });
  const call = (name, fn) => (...args) => {
    // The log keeps what a test asks about (the call and its path), never the bytes: a fake that kept them would hold the heap of the product.
    calls.push({ name, path: args[0], size: args[1]?.byteLength });
    pending++;
    const done = () => { pending--; };
    const result = hooks[name] ? hooks[name](fn, ...args) : fn(...args);
    result.then(done, done);
    return result;
  };
  const IOUtils = {
    write: call('write', async (p, data, options = {}) => {
      const mode = options.mode || 'overwrite';
      if (mode === 'append' && !fs.existsSync(p))
        throw notFound(p);
      if (mode === 'create' && fs.existsSync(p))
        throw new Error(`already exists: ${p}`);
      // The bytes are copied at the call, as the engine does: what the caller holds afterwards is its own.
      const bytes = Buffer.from(new Uint8Array(data.buffer, data.byteOffset, data.byteLength));
      await (mode === 'overwrite' || mode === 'create' ? fs.promises.writeFile(p, bytes) : fs.promises.appendFile(p, bytes));
      return bytes.length;
    }),
    read: call('read', async p => {
      try {
        return new Uint8Array(await fs.promises.readFile(p));
      } catch (e) {
        throw notFound(p);
      }
    }),
    remove: call('remove', async (p, options = {}) => {
      const { ignoreAbsent = true, recursive = false } = options;
      if (!fs.existsSync(p)) {
        if (ignoreAbsent)
          return;
        throw notFound(p);
      }
      if (fs.statSync(p).isDirectory() && !recursive && fs.readdirSync(p).length)
        throw new Error(`directory is not empty: ${p}`);
      await fs.promises.rm(p, { recursive, force: true });
    }),
    makeDirectory: call('makeDirectory', async (p, options = {}) => {
      const { createAncestors = true, ignoreExisting = true } = options;
      if (fs.existsSync(p) && !ignoreExisting)
        throw new Error(`already exists: ${p}`);
      if (!createAncestors && !fs.existsSync(path.dirname(p)))
        throw notFound(path.dirname(p));
      await fs.promises.mkdir(p, { recursive: true });
    }),
    exists: call('exists', async p => fs.existsSync(p)),
  };
  const PathUtils = {
    get localProfileDir() { return profile; },
    join: (...parts) => path.join(...parts),
  };
  // Resolves when no call is under way and none was made for a while: the chains of the product start the next step in a
  // microtask after the end of the one before, so "no call under way" alone can be true between two steps.
  const whenIdle = async () => {
    let seen = -1;
    while (pending > 0 || calls.length !== seen) {
      seen = calls.length;
      await new Promise(resolve => setTimeout(resolve, 15));
    }
  };
  return { IOUtils, PathUtils, profile, hooks, calls, whenIdle };
}

// The copy service of the bodies (juggler/bodytee, nsIJugglerBodyTee), as far as NetworkObserver.js asks of it. Source:
// juggler/bodytee/nsJugglerBodyTee.cpp and Mozilla's nsStreamListenerTee. ONE serial queue (a task starts when the one before it ended);
// a tee that hands the stream the channel gave, as it is, to the original listener and queues the bytes the listener read (the fake streams
// of the tests are read whole, as the listener of a channel reads its stream); a finish that settles on the queue, after the writes before
// it; a giveUp that stops the writes and deletes the file on the queue; a folder removal on the same queue. The disk is the IOUtils of
// fakeIO(), so its hooks (a write that is refused, a folder that never answers, a slow remove) stand for what the disk does to the real
// queue. `opened` is every copy, with the chunks its tee received, for the tests that ask about them; `reading` is true while the tee
// reads a stream, so that a test can tell the bytes the product read itself from the ones the tee read. `hooks.beforeListener(request, stream,
// offset, count)` runs in the tee before it gives the chunk to the original listener, as the steps of nsStreamListenerTee::OnDataAvailable
// that can fail do (the tee of the stream); a hook that throws leaves the chunk unreached. `reached` of a copy is the one of the real one
// (nsJugglerBodyTee.cpp, the forwarder): the last chunk, after startChunk(), that was given to the original listener, whatever it did.
export function fakeBodyTee(io) {
  let queue = Promise.resolve();
  const enqueue = task => {
    const run = queue.then(task);
    queue = run.then(() => {}, () => {});
    return run;
  };
  const bytesOf = (stream, count) => {
    const data = stream.data;
    return (typeof data === 'string' ? Buffer.from(data, 'latin1') : Buffer.from(data)).subarray(0, count);
  };
  const service = {
    opened: [],
    reading: false,
    hooks: {},
    open(filePath, original) {
      const copy = { path: filePath, received: [], reached: false, stopped: false, failed: false, closed: false, directoryMade: false, finished: null, gone: null };
      const tee = {
        onDataAvailable(request, stream, offset, count) {
          copy.received.push({ request, stream, offset, count });
          service.hooks.beforeListener?.(request, stream, offset, count);
          try {
            copy.reached = true;
            return original.onDataAvailable(request, stream, offset, count);
          } finally {
            service.reading = true;
            let bytes;
            try {
              bytes = bytesOf(stream, count);
            } finally {
              service.reading = false;
            }
            enqueue(async () => {
              if (copy.stopped || copy.failed || copy.closed)
                return;
              try {
                if (!copy.directoryMade) {
                  await io.IOUtils.makeDirectory(path.dirname(filePath), { createAncestors: true, ignoreExisting: true });
                  copy.directoryMade = true;
                }
                await io.IOUtils.write(filePath, bytes, { mode: 'appendOrCreate' });
              } catch (e) {
                copy.failed = true;
              }
            });
          }
        },
      };
      const handle = {
        copy,
        // Null once the copy was finished or given up: the original listener is not held any longer.
        get listener() { return copy.finished || copy.gone ? null : tee; },
        startChunk() { copy.reached = false; },
        get reached() { return !copy.finished && !copy.gone && copy.reached; },
        finish() {
          copy.finished ||= enqueue(async () => {
            copy.closed = true;
            return !copy.failed && !copy.stopped;
          });
          return copy.finished;
        },
        giveUp() {
          copy.stopped = true;
          copy.gone ||= enqueue(async () => {
            copy.closed = true;
            await io.IOUtils.remove(filePath, { ignoreAbsent: true }).catch(() => {});
            return true;
          });
          return copy.gone;
        },
      };
      service.opened.push(handle);
      return handle;
    },
    removeFolder(folder) {
      return enqueue(() => io.IOUtils.remove(folder, { recursive: true, ignoreAbsent: true }).then(() => true, () => false));
    },
  };
  return service;
}

// nsIPermissionManager, as far as the Juggler uses it. A permission is keyed by the principal's origin WITH its
// userContextId (permissions are isolated by user context) and the type; addFromPrincipal on the same key replaces it.
// removePermissionsWithAttributes(pattern JSON, includeTypes, excludeTypes) removes the permissions whose origin
// attributes match the pattern, restricted to the included types when the list is not empty, never the excluded ones
// (ClearDataService.sys.mjs: the two PermissionsCleaners call it exactly so).
function fakePermissionManager() {
  const entries = new Map();
  const keyOf = (principal, type) => `${principal.origin}^userContextId=${principal.originAttributes.userContextId}|${type}`;
  return {
    entries,
    addFromPrincipal(principal, type, action) {
      entries.set(keyOf(principal, type), { principal, type, action });
    },
    removeFromPrincipal(principal, type) {
      entries.delete(keyOf(principal, type));
    },
    removePermissionsWithAttributes(patternJson, includeTypes, excludeTypes) {
      const pattern = JSON.parse(patternJson);
      for (const [key, entry] of [...entries]) {
        if (!Object.entries(pattern).every(([name, value]) => entry.principal.originAttributes[name] === value))
          continue;
        if (includeTypes.length && !includeTypes.includes(entry.type))
          continue;
        if (excludeTypes.includes(entry.type))
          continue;
        entries.delete(key);
      }
    },
  };
}

const SHUTDOWN_EXCEPTION_PERMISSION = 'persist-data-on-shutdown';

// FACT (a), ContextualIdentityService.sys.mjs:562 + ClearDataService.sys.mjs:1367-1371, 1475-1479, 2499-2525:
// CIS.remove(userContextId) calls Services.clearData.deleteDataFromOriginAttributesPattern({userContextId}); the
// PermissionsCleaners run Services.perms.removePermissionsWithAttributes(pattern, ...) for it. Only the permission
// cleaners are modelled (cookies, storage, ... are not registries of the Juggler).
function fakeClearData(perms) {
  return {
    deleteDataFromOriginAttributesPattern(pattern) {
      const patternString = JSON.stringify(pattern);
      // The shutdown-exception cleaner (ClearDataService.sys.mjs:1367-1371), then the general one (1475-1479).
      perms.removePermissionsWithAttributes(patternString, [SHUTDOWN_EXCEPTION_PERMISSION], []);
      perms.removePermissionsWithAttributes(patternString, [], [SHUTDOWN_EXCEPTION_PERMISSION]);
    },
  };
}

// FACT (b), nsCertOverrideService.cpp:675-702: a map userContextId -> bool. set...ForUserContext(id, b) is put(id, b)
// (true or false); only reset...ForUserContext(id) removes the key. Nothing clears it when a container is removed.
// (The real service answers NS_ERROR_NOT_AVAILABLE unless XPCSHELL_TEST_PROFILE_DIR or IsDebugger() holds: the
// success path is what is modelled, as the engine of the product must be built to allow it.)
function fakeCertOverrideService() {
  const perUserContext = new Map();
  return {
    perUserContext,
    setDisableAllSecurityChecksAndLetAttackersInterceptMyDataForUserContext(userContextId, disable) {
      perUserContext.set(userContextId, disable);
    },
    resetDisableAllSecurityChecksAndLetAttackersInterceptMyDataForUserContext(userContextId) {
      perUserContext.delete(userContextId);
    },
  };
}

// ContextualIdentityService: create() hands out ids that count up and are never reused (GoneContexts.js says the
// same of the engine); remove() is FACT (a).
function fakeContextualIdentityService(Services) {
  let next = 10;
  const identities = [];
  return {
    identities,
    create(name) {
      const identity = { name, userContextId: next++, public: true };
      identities.push(identity);
      return identity;
    },
    remove(userContextId) {
      const index = identities.findIndex(i => i.userContextId === userContextId);
      if (index === -1)
        return false;
      Services.clearData.deleteDataFromOriginAttributesPattern({ userContextId });
      identities.splice(index, 1);
      return true;
    },
    getPublicIdentityFromId: userContextId => identities.find(i => i.userContextId === userContextId && i.public),
    getPublicIdentities: () => identities.filter(i => i.public),
    closeContainerTabs() {},
  };
}

// nsIPrefBranch as the Juggler reads and writes it (TrrPrefs, StealthCursor).
function fakePrefs() {
  const user = new Map();
  const observers = new Map();
  const get = (name, fallback) => {
    if (user.has(name))
      return user.get(name);
    if (fallback === undefined)
      throw new Error('NS_ERROR_UNEXPECTED ' + name);
    return fallback;
  };
  return {
    user, observers,
    prefHasUserValue: name => user.has(name),
    getIntPref: get, getBoolPref: get, getStringPref: get,
    setIntPref: (name, value) => user.set(name, value),
    setBoolPref: (name, value) => user.set(name, value),
    setStringPref: (name, value) => user.set(name, value),
    clearUserPref: name => user.delete(name),
    addObserver: (name, observer) => {
      if (!observers.has(name))
        observers.set(name, new Set());
      observers.get(name).add(observer);
    },
    removeObserver: (name, observer) => observers.get(name)?.delete(observer),
  };
}

// nsIObserverService: a function or an object with observe() (Helper.addObserver passes functions).
function fakeObserverService() {
  const topics = new Map();
  return {
    topics,
    addObserver(observer, topic) {
      if (!topics.has(topic))
        topics.set(topic, []);
      topics.get(topic).push(observer);
    },
    removeObserver(observer, topic) {
      const list = topics.get(topic);
      const index = list ? list.indexOf(observer) : -1;
      if (index >= 0)
        list.splice(index, 1);
    },
    notifyObservers(subject, topic, data) {
      for (const observer of [...(topics.get(topic) || [])])
        typeof observer === 'function' ? observer(subject, topic, data) : observer.observe(subject, topic, data);
    },
  };
}

// Services.ppmm.sharedData: a Map the parent writes and every content process reads (set/get/has/delete/flush).
function fakeSharedData() {
  const data = new Map();
  return {
    data,
    set: (key, value) => { data.set(key, value); },
    get: key => data.get(key),
    has: key => data.has(key),
    delete: key => { data.delete(key); },
    flush() {},
  };
}

// ---------------------------------------------------------------------------------------------------------------
// Windows, tabs, browsers.

class FakeBrowser extends FakeEventTarget {
  constructor(browserId, browsingContextId) {
    super();
    // What TargetRegistry reads and writes on the top browsing context of a tab.
    this.browsingContext = { id: browsingContextId, browserId, parent: null, opener: null, children: [], docShell: {} };
    this.progressListeners = [];
    const style = { setProperty() {}, removeProperty() {} };
    this.style = style;
    this._stack = { style };
    this.tabDialogBox = { getContentDialogManager: () => ({ dialogs: [] }) };
    this.ownerDocument = { getElementById: () => null };
  }
  addProgressListener(listener) { this.progressListeners.push(listener); }
  removeProgressListener(listener) {
    const index = this.progressListeners.indexOf(listener);
    if (index >= 0)
      this.progressListeners.splice(index, 1);
  }
  closest() { return this._stack; }
  getBoundingClientRect() { return { x: 0, y: 0, top: 0, width: 800, height: 600 }; }
}

// ---------------------------------------------------------------------------------------------------------------
// The content process on the other end of a root: a real SimpleChannel whose handlers answer whatever is asked.
// (The actor stands for JugglerFrameParent, the one in the parent; the content channel for content/main.js.)

function startContent(SimpleChannel, label, browsingContext) {
  const channel = new SimpleChannel('content-' + label, 'process-' + label);
  const content = { label, channel, calls: [] };
  const handler = new Proxy({}, {
    get: (_, method) => typeof method !== 'string' ? undefined : (...args) => {
      content.calls.push(method);
      return { answeredBy: label };
    },
  });
  channel.register('page', handler);
  channel.register('', handler);
  const actor = {
    browsingContext,
    actorName: 'JugglerFrame',
    receiveMessage() {},
    sendAsyncMessage(name, obj) {
      queueMicrotask(() => channel._onMessage(structuredClone(obj)));
    },
  };
  channel.setTransport({
    sendMessage: obj => actor.receiveMessage({ data: structuredClone(obj) }),
    dispose() {},
  });
  content.actor = actor;
  return content;
}

// ---------------------------------------------------------------------------------------------------------------
// The whole engine side, and the real Juggler modules on top of it.

// `beforeJugglerStarts(io)` runs just before the NetworkObserver is built (Juggler's start): a test plants the leftovers of a
// run that crashed, or slows a call of IOUtils, there.
export function buildWorld({ beforeJugglerStarts } = {}) {
  const prefs = fakePrefs();
  prefs.user.set('network.trr.uri', 'https://doh.example.test/dns-query');   // the core's declaration (TrrPrefs.js)
  const perms = fakePermissionManager();
  const obs = fakeObserverService();
  const sharedData = fakeSharedData();
  const certOverride = fakeCertOverrideService();
  const wmListeners = [];

  const Services = {
    prefs, obs, perms,
    clearData: fakeClearData(perms),
    ppmm: { sharedData },
    // no window of the double has the front
    focus: { activeWindow: null },
    scriptSecurityManager: {
      createContentPrincipal: (uri, attrs) => ({
        spec: uri.spec,
        origin: new URL(uri.spec).origin,
        originAttributes: { userContextId: attrs.userContextId ?? 0 },
      }),
    },
    // Services.tm.dispatchToMainThread: a later task of the main thread.
    tm: { dispatchToMainThread: callback => void setTimeout(callback, 0) },
    wm: {
      listeners: wmListeners,
      addListener: listener => wmListeners.push(listener),
      getEnumerator: () => [],
    },
  };
  const ContextualIdentityService = fakeContextualIdentityService(Services);

  const io = fakeIO();
  beforeJugglerStarts?.(io);
  const bodyTee = fakeBodyTee(io);
  const NetUtil = { newURI: spec => ({ spec, host: new URL(spec).hostname }) };

  const Ci = {
    nsIHttpChannel: iface('nsIHttpChannel'),
    nsIUploadChannel: iface('nsIUploadChannel'),
    nsIUploadChannel2: iface('nsIUploadChannel2'),
    nsISeekableStream: iface('nsISeekableStream'),
    nsITellableStream: iface('nsITellableStream'),
    nsICloneableInputStream: iface('nsICloneableInputStream'),
    // A channel with a `contentEncodings` is an encoded channel (the fake HTTP channel is one class; the engine's is both).
    nsIEncodedChannel: Object.defineProperty(iface('nsIEncodedChannel'), Symbol.hasInstance, { value: channel => !!channel && channel.contentEncodings !== undefined }),
    nsITraceableChannel: iface('nsITraceableChannel'),
    nsIHttpChannelInternal: iface('nsIHttpChannelInternal'),
    nsITimedChannel: iface('nsITimedChannel'),
    nsINetworkInterceptController: iface('nsINetworkInterceptController'),
    nsIInterceptedChannel: iface('nsIInterceptedChannel'),
    nsIAuthPrompt: iface('nsIAuthPrompt'),
    nsIAuthPrompt2: iface('nsIAuthPrompt2'),
    nsIAuthPromptProvider: iface('nsIAuthPromptProvider'),
    nsIInterfaceRequestor: iface('nsIInterfaceRequestor'),
    nsIStreamListener: iface('nsIStreamListener'),
    nsIAuthInformation: iface('nsIAuthInformation', { AUTH_PROXY: 1, PREVIOUS_FAILED: 2 }),
    nsIProtocolProxyChannelFilter: iface('nsIProtocolProxyChannelFilter'),
    nsITransportSecurityInfo: iface('nsITransportSecurityInfo', { TLS_VERSION_1: 1, TLS_VERSION_1_1: 2, TLS_VERSION_1_2: 3, TLS_VERSION_1_3: 4 }),
    nsIContentPolicy: iface('nsIContentPolicy', { TYPE_OTHER: 1 }),
    nsIChannelEventSink: iface('nsIChannelEventSink', { REDIRECT_INTERNAL: 4, REDIRECT_STS_UPGRADE: 8 }),
    nsIRequest: iface('nsIRequest', { LOAD_NORMAL: 0, LOAD_BYPASS_CACHE: 1 << 24, INHIBIT_CACHING: 1 << 7 }),
    nsIWebProgress: iface('nsIWebProgress', { NOTIFY_LOCATION: 1 << 2 }),
    nsIWebProgressListener: iface('nsIWebProgressListener'),
    nsISupportsWeakReference: iface('nsISupportsWeakReference'),
    nsIAppWindow: iface('nsIAppWindow'),
    nsIDOMWindowInternal: iface('nsIDOMWindowInternal'),
    nsIPermissionManager: iface('nsIPermissionManager', { ALLOW_ACTION: 1, DENY_ACTION: 2, EXPIRE_NEVER: 0 }),
    nsICertOverrideService: iface('nsICertOverrideService'),
    nsIProxyInfo: iface('nsIProxyInfo', { CARRIES_COHERENT_UDP: 1 }),
    nsIJugglerBodyTee: iface('nsIJugglerBodyTee'),
    nsIScreencastServiceClient: iface('nsIScreencastServiceClient'),
    nsIUUIDGenerator: iface('nsIUUIDGenerator'),
    nsICookie: iface('nsICookie', { SAMESITE_UNSET: 0, SAMESITE_NONE: 1, SAMESITE_LAX: 2, SAMESITE_STRICT: 3, SCHEME_UNSET: 0 }),
    nsICookieValidation: iface('nsICookieValidation', { eOK: 0 }),
    nsIWebBrowserChrome: iface('nsIWebBrowserChrome', { CHROME_MINIMAL_POPUP: 1 << 30 }),
  };

  // The protocol proxy service: only what the Juggler asks of it (a registered filter, a proxy info).
  const proxyService = {
    filters: [],
    registerChannelFilter(filter) { this.filters.push(filter); },
    newProxyInfoWithAuth: (type, host, port) => ({ proxyInfoOf: `${type}://${host}:${port}` }),
  };

  const Cc = {
    '@mozilla.org/uuid-generator;1': { getService: () => ({ generateUUID: () => ({ toString: () => '{' + crypto.randomUUID() + '}' }) }) },
    '@mozilla.org/security/certoverride;1': { getService: () => certOverride },
    '@mozilla.org/juggler/body-tee;1': { getService: () => bodyTee },
    // Read by the TargetRegistry of a base older than this file, when a test is run against it: with it the base reaches the assertion.
    '@mozilla.org/uriloader/external-helper-app-service;1': { getService: () => ({ setDownloadInterceptor() {} }) },
    '@mozilla.org/network/protocol-proxy-service;1': { getService: () => proxyService },
    // convertString (NetworkObserver.js): a string input stream, a stream loader and the stream converter service. The converter
    // is the decoder of node for the encodings a response says (gzip, deflate, br); it hands the bytes to the loader at the stop.
    '@mozilla.org/io/string-input-stream;1': { createInstance: () => ({ setByteStringData(data) { this.data = data; } }) },
    '@mozilla.org/network/stream-loader;1': { createInstance: () => ({ init(observer) { this.observer = observer; } }) },
    '@mozilla.org/streamConverters;1': {
      getService: () => ({
        asyncConvertData(source, dest, loader) {
          const decoders = { gzip: zlib.gunzipSync, 'x-gzip': zlib.gunzipSync, deflate: zlib.inflateSync, br: zlib.brotliDecompressSync };
          if (!decoders[source] || dest !== 'uncompressed')
            throw new Error(`no converter from ${source} to ${dest}`);
          let input = '';
          return {
            onStartRequest() {},
            onDataAvailable(request, stream) { input += stream.data; },
            onStopRequest() {
              const bytes = new Uint8Array(decoders[source](Buffer.from(input, 'latin1')));
              loader.observer.onStreamComplete(loader, null, 0, bytes.length, bytes);
            },
          };
        },
      }),
    },
    // '@mozilla.org/juggler/screencast;1' is absent: TargetRegistry.js reads it in a try/catch and runs with null
    // (a build with no screencast service); no page here starts a screencast.
  };

  // nsIComponentRegistrar, as far as Juggler uses it: what it registered, by contract id.
  const componentRegistrar = {
    factories: new Map(),
    QueryInterface() { return this; },
    registerFactory(cid, name, contractID, factory) { this.factories.set(contractID, factory); },
  };

  const Components = {
    classes: Cc, interfaces: Ci, results: Cr, utils: { reportError() {}, printStderr() {} }, manager: componentRegistrar,
  };

  // ---- the modules, in dependency order ----
  const modules = {};
  const ChromeUtils = {
    generateQI: () => function QueryInterface() { return this; },
    getAllDOMProcesses: () => [],
    importESModule(url) {
      const name = url.split('/').pop();
      if (name === 'Trace.js')
        return {};   // the diagnostic trace is off (Trace.js: off unless the environment asks)
      if (!(name in modules))
        throw new Error('registries_return_to_start: the product file asks for a module nobody provides: ' + url);
      return modules[name];
    },
  };
  const dump = () => {};

  modules['EventEmitter.sys.mjs'] = { EventEmitter };
  modules['Timer.sys.mjs'] = { setTimeout, clearTimeout };
  modules['Preferences.sys.mjs'] = { Preferences: { get: (name, fallback) => fallback } };
  modules['ContextualIdentityService.sys.mjs'] = { ContextualIdentityService };
  modules['NetUtil.sys.mjs'] = { NetUtil };
  modules['AppConstants.sys.mjs'] = { AppConstants: { BROWSER_CHROME_URL: 'chrome://browser/content/browser.xhtml' } };
  // ChannelEventSink.sys.mjs registers a component and a category with the engine; here only the collector list
  // matters (the redirect path is not part of this scenario).
  const collectors = new Set();
  modules['ChannelEventSink.sys.mjs'] = { ChannelEventSinkFactory: { getService: () => ({ registerCollector: c => collectors.add(c) }) } };
  // EarlyProxyHold.sayWhenHeldTooLong: a diagnostic timer, not a registry.
  modules['EarlyProxyHold.js'] = { sayWhenHeldTooLong() {} };

  modules['Helper.js'] = load('Helper.js', { Cc, Ci, Cr, ChromeUtils, Services }, ['Helper']);
  modules['Say.js'] = load('Say.js', { Components }, ['say']);
  const { SimpleChannel } = load('SimpleChannel.js', { dump: () => {} }, ['SimpleChannel']);
  modules['GoneContexts.js'] = load('GoneContexts.js', {}, ['GoneContexts']);
  modules['TrrPrefs.js'] = load('TrrPrefs.js', { Services, URL }, ['roadEntry', 'roadsFor', 'syncTrrPrefs', 'trrStateFor']);
  // SessionRoute.js asks the engine where the name of a SOCKS record goes (nsIJugglerExitReflex); it gets its own copy of Cc and Ci with
  // that service, so that no other module of the world finds a service whose other methods this world does not model.
  const routeScope = { Cc, Ci, Cr, Components, ChromeUtils, Services, TextEncoder, btoa };
  giveTheEngine(routeScope);
  modules['SessionRoute.js'] = load('SessionRoute.js', routeScope, ['deriveRoad', 'newProxyInfoFor', 'proxyInfoForChannel', 'proxyForHost']);
  modules['ContentMux.js'] = load('ContentMux.js', { ChromeUtils }, ['ContentMux']);
  modules['StealthCursor.js'] = load('StealthCursor.js', { Services }, ['StealthCursor']);
  const { NetworkObserver, PageNetwork } = load('NetworkObserver.js', { Components, ChromeUtils, Services, dump, atob, btoa, IOUtils: io.IOUtils, PathUtils: io.PathUtils }, ['NetworkObserver', 'PageNetwork']);
  // `SimpleChannel` is a global of the browser-process scope in the product: components/Juggler.js:8 loads it there
  // with loadSubScript, and TargetRegistry.js:743 uses it by that name.
  const { TargetRegistry, PageTarget, BrowserContext } = load('TargetRegistry.js', { Ci, Cc, Components, ChromeUtils, Services, dump, SimpleChannel }, ['TargetRegistry', 'PageTarget', 'BrowserContext']);
  const { GoneContexts } = modules['GoneContexts.js'];

  // ---- windows and tabs ----
  let nextBrowserId = 100;
  let nextBrowsingContextId = 500;
  let nextChannelId = 1000;
  const contents = [];

  const engine = {
    Services, Ci, Cr, perms, sharedData, certOverride, ContextualIdentityService, proxyService, collectors, prefs,
    contents,

    // A chrome window with a tab container, as the browser opens one for a page (TargetRegistry._newPageInternal: a
    // window of its own per page). It starts with no tab; openTab() adds one and fires TabOpen.
    async openWindow() {
      const win = new FakeEventTarget();
      const tabContainer = new FakeEventTarget();
      Object.assign(win, {
        isChromeWindow: true,
        document: { readyState: 'complete' },
        delayedStartupPromise: Promise.resolve(),
        devicePixelRatio: 1,
        fullScreen: false,
        innerWidth: 800,
        innerHeight: 600,
        QueryInterface() { return this; },
        getInterface() { return this; },
        focus() {},
        resizeBy() {},
      });
      win.gBrowser = {
        tabContainer,
        tabs: [],
        get browsers() { return this.tabs.map(tab => tab.linkedBrowser); },
        // `beforeTabOpen(browser)` runs before TabOpen: the actor of the tab's about:blank usually arrives BEFORE the
        // TabOpen that creates the target (TargetRegistry.js:220-223).
        openTab(userContextId, beforeTabOpen) {
          const browser = new FakeBrowser(nextBrowserId++, nextBrowsingContextId++);
          const tab = { userContextId, linkedBrowser: browser, openerTab: undefined };
          this.tabs.push(tab);
          if (beforeTabOpen)
            beforeTabOpen(browser);
          tabContainer.dispatch('TabOpen', { target: tab });
          return tab;
        },
        // The last tab of a window closes its window (browser.tabs.closeWindowWithLastTab, the behaviour
        // TargetRegistry.PageTarget.closeCrashedTab describes): Services.wm listeners get
        // onCloseWindow while the tab is still listed, and TargetRegistry disposes the page from there
        // (its onCloseWindow listener). Any other tab fires TabClose. NOT READ FROM THE ENGINE SOURCE: that the last-tab
        // case sends no TabClose before onCloseWindow; both ways end in onTabCloseListener -> PageTarget.dispose.
        removeTab: tab => {
          const tabs = win.gBrowser.tabs;
          if (tabs.length === 1) {
            for (const listener of wmListeners)
              listener.onCloseWindow(win);
            tabs.splice(0, 1);
          } else {
            tabs.splice(tabs.indexOf(tab), 1);
            tabContainer.dispatch('TabClose', { target: tab });
          }
        },
      };
      for (const listener of wmListeners)
        await listener.onOpenWindow(win);
      return win;
    },

    // The content process of a root: see startContent.
    newContent(browsingContext, label) {
      const content = startContent(SimpleChannel, label, browsingContext);
      contents.push(content);
      return content;
    },

    // An http channel as necko hands it to the observers.
    // `contentEncoding` makes it an encoded channel whose response says that encoding (the body arrives as the server sent it).
    newChannel({ url, browsingContext, userContextId, listener, contentEncoding }) {
      const channel = new Ci.nsIHttpChannel();
      Object.assign(channel, {
        channelId: nextChannelId++,
        isMainDocumentChannel: false,
        URI: { spec: url, host: new URL(url).hostname },
        // nsIPropertyBag2 of an http channel: a test sets the properties the engine sets on the channel.
        properties: new Map(),
        hasKey(key) { return this.properties.has(key); },
        getPropertyAsACString(key) { return this.properties.get(key); },
        requestMethod: 'GET',
        loadInfo: {
          frameBrowsingContext: browsingContext,
          originAttributes: { userContextId },
          externalContentPolicyType: 1,
          internalContentPolicyType: 1,
        },
        visitRequestHeaders() {},
        visitResponseHeaders() {},
        setRequestHeader() {},
        responseStatus: 200,
        responseStatusText: 'OK',
        responseEndTime: 1000,
        transferSize: 5,
        encodedBodySize: 5,
        protocolVersion: 'h2',
        notificationCallbacks: null,
        listener,
        setNewListener(newListener) { const previous = this.listener; this.listener = newListener; return previous; },
      });
      if (contentEncoding) {
        Object.assign(channel, {
          contentEncodings: true,
          applyConversion: false,
          getResponseHeader: name => (name === 'Content-Encoding' ? contentEncoding : ''),
        });
      }
      return channel;
    },

    // What necko does for a channel that reached http-on-modify-request: asks its callbacks for the interception
    // controller, asks whether to prepare an interception and, when it does, hands over the intercepted channel.
    // Returns the intercepted channel when one was handed over.
    offerToInterceptController(channel) {
      const controller = channel.notificationCallbacks.getInterface(Ci.nsINetworkInterceptController);
      if (!controller.shouldPrepareForIntercept(channel.URI, channel))
        return null;
      const intercepted = {
        QueryInterface() { return this; },
        resetInterceptionWithURI() { this.resumed = true; },
        cancelInterception() { this.cancelled = true; },
        interceptAfterServiceWorkerResets() {},
      };
      controller.channelIntercepted(intercepted);
      return intercepted;
    },
  };

  // ---- the real objects ----
  const registry = new TargetRegistry({ survivesLastWindow: true });
  const observer = new NetworkObserver(registry, null);
  // Browser.setNoBrowserProxy: the session's road is decided (a real command's effect), the direct line of the home.
  registry.setNoBrowserProxy({
    forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
    exit: { v4: true, v6: '2001:db8::1', udp: 'whole' },
  });

  return { engine, registry, observer, PageNetwork, PageTarget, BrowserContext, GoneContexts, SimpleChannel, Services, modules, Ci, Cr, io, bodyTee, componentRegistrar };
}
