// The engine (Gecko) side of the Juggler parent-process code, for every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs.
//
// Rule of this file: a fake models what the ENGINE does, with the source cited, and never releases something the
// product code would have to release. Where the engine behaviour is not read from source it says so. The product
// files themselves (TargetRegistry.js, NetworkObserver.js, ContentMux.js, SimpleChannel.js, Helper.js,
// GoneContexts.js, SessionRoute.js, TrrPrefs.js, StealthCursor.js) are loaded unchanged, as the other tests of this
// folder load them (vm, `export ` stripped).

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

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

export function buildWorld() {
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

  const NetUtil = { newURI: spec => ({ spec, host: new URL(spec).hostname }) };

  const Ci = {
    nsIHttpChannel: iface('nsIHttpChannel'),
    nsIUploadChannel: iface('nsIUploadChannel'),
    nsIUploadChannel2: iface('nsIUploadChannel2'),
    nsISeekableStream: iface('nsISeekableStream'),
    nsITellableStream: iface('nsITellableStream'),
    nsICloneableInputStream: iface('nsICloneableInputStream'),
    nsIEncodedChannel: iface('nsIEncodedChannel'),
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
    '@mozilla.org/network/protocol-proxy-service;1': { getService: () => proxyService },
    '@mozilla.org/uriloader/external-helper-app-service;1': { getService: () => ({ setDownloadInterceptor() {} }) },
    // '@mozilla.org/juggler/screencast;1' is absent: TargetRegistry.js reads it in a try/catch and runs with null
    // (a build with no screencast service); no page here starts a screencast.
  };

  // XPCOM stream classes that NetworkObserver builds with Components.Constructor to copy a body: plumbing only,
  // bytes in, the same bytes out.
  const constructors = {
    '@mozilla.org/binaryinputstream;1': function (stream) { return { readBytes: count => stream.data.slice(0, count) }; },
    '@mozilla.org/binaryoutputstream;1': function (out) { return { writeBytes: data => { out.data = data; } }; },
    '@mozilla.org/storagestream;1': function () {
      const out = { data: '' };
      return { getOutputStream: () => out, newInputStream: () => ({ data: out.data }) };
    },
  };
  const Components = {
    classes: Cc, interfaces: Ci, results: Cr, utils: { reportError() {}, printStderr() {} }, manager: {},
    Constructor: contract => constructors[contract],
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
  modules['Timer.sys.mjs'] = { setTimeout };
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
  modules['TrrPrefs.js'] = load('TrrPrefs.js', { Services, URL }, ['syncTrrPrefs']);
  modules['SessionRoute.js'] = load('SessionRoute.js', { Cc, Ci, Cr, Components, ChromeUtils, TextEncoder, btoa }, ['newProxyInfoFor', 'proxyForHost']);
  modules['ContentMux.js'] = load('ContentMux.js', { ChromeUtils }, ['ContentMux']);
  modules['StealthCursor.js'] = load('StealthCursor.js', { Services }, ['StealthCursor']);
  const { NetworkObserver, PageNetwork } = load('NetworkObserver.js', { Components, ChromeUtils, Services, dump, atob, btoa }, ['NetworkObserver', 'PageNetwork']);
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
    newChannel({ url, browsingContext, userContextId, listener }) {
      const channel = new Ci.nsIHttpChannel();
      Object.assign(channel, {
        channelId: nextChannelId++,
        isMainDocumentChannel: false,
        URI: { spec: url, host: new URL(url).hostname },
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
  registry.setNoBrowserProxy();   // Browser.setNoBrowserProxy: the session's road is decided (a real command's effect)

  return { engine, registry, observer, PageNetwork, PageTarget, BrowserContext, GoneContexts, SimpleChannel, Services, modules, Ci, Cr };
}
