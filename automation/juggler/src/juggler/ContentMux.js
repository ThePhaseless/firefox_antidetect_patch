/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";
// No Gecko dependency: the channel is injected (`createChannel`), so a node test loads this file.

// A diagnostic trace, off unless the parent's environment asks for it (Trace.js). Tolerant: a file loaded
// where there is no Gecko (a node test) traces nothing.
let traceMux = () => {};
try {
  const traceMuxModule = ChromeUtils.importESModule('resource://gre/modules/juggler/Trace.js');
  if (traceMuxModule && typeof traceMuxModule.trace === 'function')
    traceMux = (...args) => { try { traceMuxModule.trace(...args); } catch (e) {} };
} catch (e) {}

// The parent's end of a page's conversation with its content processes.
//
// A page is held by one content process per fragment root: the document of the top, and every frame
// whose parent is in another process (with sites isolated, a cross-site iframe). Each root has its own
// channel to its own actor; the PageHandler still sees one channel, with `connect(ns)` for what it
// sends and `register(ns, handlers)` for what it receives, and the mux decides where a message goes.
//
// What it sends is routed by method name (`ROUTES`): by execution context, by frame, by the parent
// of a frame, to the main root, or to every root that has an actor. What it receives is fanned in from
// every root, with the root it came from as the second argument of the handler: `(payload, {rootId})`.
// The mux also keeps what only it can know across roots: which root holds an execution context, a
// worker, an armed click landing.

// Method -> where it goes. `kind`: 'ctx' (by executionContextId), 'frame' (the root of frameId),
// 'parentOf' (the root of the parent of childFrameId), 'main' (the main root), 'broadcast' (every root
// with an actor).
const byContext = p => ({kind: 'ctx', id: p.executionContextId});
const byFrame = p => ({kind: 'frame', id: p.frameId});
const toMain = () => ({kind: 'main'});
const toAll = () => ({kind: 'broadcast'});
// A command that only READS, for a frame, and can be asked again of whatever root holds the frame by the time
// the one it was sent to is gone (a frame that left its process for another, or for its parent's). Not the
// commands with effects, and not those that carry an object or a context: a reference belongs to a document, and
// "Cannot find object" is the right answer for one that is gone.
const retryingOnRootGone = route => Object.assign(params => route(params), {retryOnRootGone: true});

// What is still heard from a process once another replaced it for a root (SimpleChannel.letPeerLeave): that a document
// was there. Anything else it says from then on would arrive after what the new process announces.
const DOCUMENT_COMMITS = new Set(['frameDocumentInserted', 'frameDocumentRestored']);
const isDocumentCommit = (namespace, methodName) => namespace === 'frames' && DOCUMENT_COMMITS.has(methodName);

// What tells that the document of a root is there, and the window global the root of `actor` has that to tell of: null
// for the initial about:blank, which may never be told, and for an actor without one.
const DOCUMENT_NEWS = new Set([...DOCUMENT_COMMITS, 'frameKnown']);
const windowToTell = actor => {
  const manager = actor && actor.manager;
  return manager && !manager.isInitialDocument ? manager.innerWindowId ?? null : null;
};

// The message of a process that tells the client the document of the window global `innerWindowId` is there.
const tellsDocumentOf = innerWindowId => (namespace, methodName, params) =>
  namespace === 'frames' && DOCUMENT_NEWS.has(methodName) && params?.[0]?.innerWindowId === innerWindowId;

// The same as RootTransport.sys.mjs:32 (MAX_RETRY_ATTEMPTS) in the BiDi transport.
export const MAX_RETRY_ATTEMPTS = 10;

// How long a command for a frame waits for the frame's root to be known (the window global of a context in
// navigation is not there yet): this many looks, `ROOT_UNKNOWN_WAIT_MS` apart. Nothing has been sent while it
// waits, so any command may.
export const ROOT_UNKNOWN_ATTEMPTS = 100;
export const ROOT_UNKNOWN_WAIT_MS = 30;

export const ROUTES = {
  // by execution context
  evaluate: byContext,
  callFunction: byContext,
  getObjectProperties: byContext,
  disposeObject: byContext,
  // by frame
  describeNode: byFrame,
  getContentSecurityPolicy: byFrame,
  elementAtom: byFrame,
  getFrameQuads: retryingOnRootGone(byFrame),
  frameViewport: retryingOnRootGone(byFrame),
  scrollIntoViewIfNeeded: byFrame,
  setFileInputFiles: byFrame,
  setUserInput: byFrame,
  selectOptions: byFrame,
  armLanding: byFrame,
  // nothing but its answer, which leaves after what the root had queued: a held cut waits for it (PageHandler._confirmCut),
  // and so does the `load` of a frame, for each process below it (PageHandler._holdLoadBehindBarrier)
  barrier: retryingOnRootGone(byFrame),
  // the frame's parent: the box of a child frame is measured where its element is
  frameBoxTransform: retryingOnRootGone(p => ({kind: 'parentOf', id: p.childFrameId})),
  // without an object: the context the node is adopted into; with one: the frame of the object
  adoptNode: p => p.objectId ? {kind: 'frame', id: p.frameId} : {kind: 'ctx', id: p.executionContextId},
  // the main root, until the input steps route them by focus and by gesture
  dispatchKeyEvent: toMain,
  insertText: toMain,
  focusHere: toMain,
  effectiveZoom: toMain,
  // the document of the top, which the first gesture on a frameLoader waits to be painted (PageHandler._awaitFirstPaint)
  firstPaint: toMain,
  awaitViewportDimensions: toMain,
  // every root with an actor
  setInitScripts: toAll,
  addBinding: toAll,
  applyContextSetting: toAll,
  setInterceptFileChooserDialog: toAll,
  ensurePermissions: toAll,
};

// Pure: where a command of the page namespaces goes. A method with no route is an error, not the main
// root: a command added without a route failed silently towards the top.
export function routeOf(method, params) {
  const route = ROUTES[method];
  if (!route)
    throw new Error('ContentMux: no route for ' + method);
  return route(params || {});
}

export class ContentMux {
  // `pageTarget`: `linkedBrowser()` and `frameIdToBrowsingContext(frameId)`. `createChannel(name, uid)`
  // makes one end of a channel to one content process (a SimpleChannel). `nextTask(callback)` runs the
  // callback in a later task of the parent's main thread (the engine passes Services.tm.dispatchToMainThread);
  // without one a microtask is used, which is enough to let the rest of the task that discarded a root finish.
  constructor({pageTarget, name, uid, createChannel, nextTask, wait}) {
    this._nextTask = nextTask || (callback => void Promise.resolve().then(callback));
    // `wait(ms)` is a promise that resolves after ms (the engine passes a timer); without one the looks that wait
    // for a root to be known follow each other at once.
    this._wait = wait || (() => Promise.resolve());
    this._pageTarget = pageTarget;
    this._name = name;
    this._uid = uid || name;
    this._createChannel = createChannel;
    this._endpoints = new Map();      // rootId -> {rootId, bc, actor, channel, isMain, contexts, workers}
    this._contexts = new Map();       // executionContextId -> {id, auxData, rootId}
    this._workerRoot = new Map();     // workerId -> rootId
    this._armed = new Map();          // muxToken -> {rootId, rootToken}
    this._nextToken = 0;
    this._registrations = new Map();  // namespace -> handlers (the fan-in, on every root)
  }

  // ---- the roots ------------------------------------------------------------------------------

  // A root is announced: the endpoint exists from now on, bound or not. Requests to an endpoint with no
  // actor wait for it, as they always did for the top.
  onRootAdded(rootId, bc) {
    const endpoint = this._ensureEndpoint(rootId, !bc.parent);
    endpoint.bc = bc;
    return endpoint;
  }

  // The actor of a root is there (a process, or a new document in it): its channel is bound to it.
  bindRoot(rootId, actor, {isMain}) {
    const endpoint = this._ensureEndpoint(rootId, isMain);
    if (endpoint.actor !== actor) {
      // A process replaced before it told its document owes it: what the next one says waits for it (letPeerLeave).
      if (endpoint.actor)
        endpoint.channel.letPeerLeave(isDocumentCommit, {owes: endpoint.untold === null ? null : tellsDocumentOf(endpoint.untold)});
      endpoint.untold = windowToTell(actor);
    }
    endpoint.actor = actor;
    endpoint.isMain = isMain;
    traceMux('mux', 'bindRoot', {name: this._name, rootId, isMain, actor: actor && actor.actorName});
    endpoint.channel.bindToActor(actor);
    return endpoint;
  }

  // The actor of a root is gone. Null when it is not the one bound any more (a new one came first: the
  // order of the two is not fixed), else the endpoint, `{rootId, isMain}`.
  unbindRoot(rootId, actor) {
    // An actor that was leaving has left; what the bound one said and still waits keeps its place (`peerGone`). Every
    // endpoint is asked: the main one changes id with the top.
    for (const known of this._endpoints.values())
      known.channel.peerGone(actor);
    const endpoint = this._endpoints.get(rootId);
    if (!endpoint || endpoint.actor !== actor) {
      traceMux('mux', 'unbindRoot: not the actor bound', {name: this._name, rootId, hasEndpoint: !!endpoint, boundActor: endpoint && endpoint.actor ? endpoint.actor.actorName : null});
      return null;
    }
    traceMux('mux', 'unbindRoot', {name: this._name, rootId, isMain: endpoint.isMain});
    endpoint.channel.resetTransport();
    endpoint.actor = null;
    // The channel keeps its pending requests across the reset, for a new actor to have them again. A request that names
    // an execution context cannot be answered by one: the context belongs to the document this actor was of, the contexts
    // of a new document are announced only after a new root is bound (their ids are unique to the session), and what a
    // new actor answers to such a request is this very error. Nothing else would end it: the actor is gone, and
    // `Runtime.evaluate` is sent plainly. A replacement bound first never gets here (`endpoint.actor !== actor`), and a
    // document that goes into the back-forward cache keeps its actor: neither is touched.
    // The same for what asks something of the document this actor was of: the barrier a `load` waits behind
    // (`barrier`). A new actor would answer it at once, the one that is gone never does, and the `load` that waits for it
    // would wait for good.
    endpoint.channel.rejectPendingWhere(({methodName, namespace, params}) => {
      if (namespace !== '' && namespace !== 'page')
        return null;
      if (methodName === 'barrier') {
        const route = ROUTES[methodName](params[0] || {});
        return new Error('Failed to find frame with id = ' + route.id);
      }
      const route = ROUTES[methodName] && ROUTES[methodName](params[0] || {});
      return route && route.kind === 'ctx' ? new Error('Failed to find execution context with id = ' + route.id) : null;
    });
    return endpoint;
  }

  // The browsing context of a root was discarded. The main root stays: it changes id with the top.
  onRootRemoved(rootId) {
    const endpoint = this._endpoints.get(rootId);
    traceMux('mux', 'onRootRemoved', {name: this._name, rootId, hasEndpoint: !!endpoint, isMain: endpoint && endpoint.isMain});
    if (endpoint && !endpoint.isMain)
      this.disposeRoot(rootId);
  }

  // A document that is not a process root was created for the browsing context of a root: the frame is now served
  // by the root of its parent, and the root that was has no process to wait for. The browsing context is NOT
  // discarded, so nothing else would end it (and a read in flight on it would wait for good).
  onRootTurnedLocal(rootId) {
    const endpoint = this._endpoints.get(rootId);
    traceMux('mux', 'onRootTurnedLocal', {name: this._name, rootId, hasEndpoint: !!endpoint, isMain: endpoint && endpoint.isMain});
    if (endpoint && !endpoint.isMain)
      this.disposeRoot(rootId);
  }

  // The process of a frame crashed: the roots of that frame and of the frames below it are gone with it.
  disposeRootsOf(browsingContext) {
    for (const endpoint of [...this._endpoints.values()]) {
      if (endpoint.isMain || !endpoint.bc)
        continue;
      for (let bc = endpoint.bc; bc; bc = bc.parent) {
        if (bc === browsingContext) {
          this.disposeRoot(endpoint.rootId);
          break;
        }
      }
    }
  }

  // Nothing is left of a root: what waits for it is refused, what it held is forgotten, its workers end.
  disposeRoot(rootId) {
    const endpoint = this._endpoints.get(rootId);
    traceMux('mux', 'disposeRoot', {name: this._name, rootId, hasEndpoint: !!endpoint});
    if (!endpoint)
      return;
    this._endpoints.delete(rootId);
    this._endWorkersOf(endpoint, this._registrations.get('page'));
    for (const id of [...endpoint.contexts])
      this._contexts.delete(id);
    endpoint.contexts.clear();
    for (const [token, armed] of [...this._armed]) {
      if (armed.rootId === rootId)
        this._armed.delete(token);
    }
    // The mark comes BEFORE the dispose: the refusal of what waits is read as "this root is gone" by the
    // sender of a command that can be asked again (`_send`), by this and by nothing in the message.
    endpoint.gone = true;
    endpoint.channel.dispose();
  }

  // The workers a root announced are gone: forgotten here and, by `handlers.pageWorkerDestroyed`, in the handler,
  // which disposes the WorkerHandler of a worker whose root went without saying so.
  _endWorkersOf(endpoint, handlers) {
    for (const workerId of [...endpoint.workers]) {
      this._workerRoot.delete(workerId);
      endpoint.workers.delete(workerId);
      if (handlers && handlers.pageWorkerDestroyed)
        handlers.pageWorkerDestroyed({workerId}, {rootId: endpoint.rootId});
    }
  }

  rootIds() {
    return [...this._endpoints.keys()];
  }

  endpointFor(rootId) {
    return this._endpoints.get(rootId);
  }

  // The endpoint of the main root. There is one: when the top changes (a new browsing context in another
  // group) it is the same endpoint under the new id, so what waits on it is sent to the new document.
  _mainEndpoint() {
    for (const endpoint of this._endpoints.values()) {
      if (endpoint.isMain)
        return endpoint;
    }
    return undefined;
  }

  _ensureEndpoint(rootId, isMain) {
    let endpoint = isMain ? this._mainEndpoint() : undefined;
    if (endpoint && endpoint.rootId !== rootId) {
      this._endpoints.delete(endpoint.rootId);
      for (const id of endpoint.contexts) {
        const context = this._contexts.get(id);
        if (context)
          context.rootId = rootId;
      }
      for (const armed of this._armed.values()) {
        if (armed.rootId === endpoint.rootId)
          armed.rootId = rootId;
      }
      endpoint.rootId = rootId;
      this._endpoints.set(rootId, endpoint);
    }
    if (!endpoint)
      endpoint = this._endpoints.get(rootId);
    if (endpoint) {
      if (isMain)
        endpoint.isMain = true;
      return endpoint;
    }
    // A page that was disposed makes no endpoint again (disposeRoot deleted them): a late command is refused, as a send
    // on a disposed connector or channel is.
    if (this._pageTarget._disposed)
      throw new Error(`ERROR: ${this._name} is already disposed! Cannot make an endpoint for root ${rootId}`);
    endpoint = {
      rootId,
      bc: null,
      actor: null,
      // The window global of the bound actor whose document is not told yet (`windowToTell`).
      untold: null,
      isMain: !!isMain,
      channel: this._createChannel(`${this._name}/root-${rootId}`, this._uid),
      contexts: new Set(),
      // The contexts this root announced for a frame it no longer holds: they were never forwarded, so their end is not either.
      staleContexts: new Set(),
      workers: new Set(),
      gone: false,
    };
    this._endpoints.set(rootId, endpoint);
    for (const [namespace, handlers] of this._registrations)
      this._installFanIn(endpoint, namespace, handlers);
    return endpoint;
  }

  // The endpoint a message for `rootId` goes to; the main root's is made on the first message.
  _endpointToSend(rootId) {
    const existing = this._endpoints.get(rootId);
    if (existing)
      return existing;
    return this._ensureEndpoint(rootId, rootId === this.mainRootId());
  }

  // ---- what the page asks of a frame, an execution context, a worker --------------------------

  mainRootId() {
    return this._pageTarget.linkedBrowser().browsingContext.id;
  }

  // The root a browsing context belongs to: up while the parent is in the same process. Null while it
  // is not known (the window global of a context in navigation is not there): the caller tries again.
  frameRootOf(browsingContext) {
    let current = browsingContext;
    while (current.parent) {
      const windowGlobal = current.currentWindowGlobal;
      if (!windowGlobal)
        return null;
      if (windowGlobal.isProcessRoot)
        break;
      current = current.parent;
    }
    return current.id;
  }

  // No frame of the page is in a process of its own.
  hasOnlyTheMainRoot() {
    for (const endpoint of this._endpoints.values()) {
      if (!endpoint.isMain)
        return false;
    }
    return true;
  }

  rootOf(frameId) {
    const browsingContext = this._pageTarget.frameIdToBrowsingContext(frameId);
    if (!browsingContext)
      throw new Error('Failed to find frame with id = ' + frameId);
    return this.frameRootOf(browsingContext);
  }

  contextRoot(executionContextId) {
    const context = this._contexts.get(executionContextId);
    if (!context)
      throw new Error('Failed to find execution context with id = ' + executionContextId);
    return context.rootId;
  }

  routeOf(method, params) {
    return routeOf(method, params);
  }

  // The armed landing a token of ours stands for, without consuming it.
  armedEntry(muxToken) {
    return this._armed.get(muxToken);
  }

  // The same, consumed: the page handler reads the verdict of an armed landing once, from the acks of the roots,
  // and nothing is sent to the root to read it.
  takeArmed(muxToken) {
    const armed = this._armed.get(muxToken);
    this._armed.delete(muxToken);
    return armed;
  }

  // Resolves when the processes that another replaced for the root of `frameId` have said all they had to
  // (SimpleChannel.letPeerLeave); null when none is leaving. For a root that is not known, those of every root.
  departed(frameId) {
    let endpoint;
    try {
      endpoint = this._endpoints.get(this.rootOf(frameId));
    } catch (e) {}
    const endpoints = endpoint ? [endpoint] : [...this._endpoints.values()];
    const waits = endpoints.map(known => known.channel.departed()).filter(Boolean);
    return waits.length ? Promise.all(waits) : null;
  }

  // ---- sending --------------------------------------------------------------------------------

  // What the PageHandler (and the target) talk through: `send(method, ...args)` is routed, `emit` is
  // `send` that nobody waits for, `dispose()` refuses what this connector still waits for on every root.
  connect(namespace) {
    const connector = {namespace, disposed: false, owns: new Map()};   // owns: endpoint -> its connector on that channel
    return {
      send: (method, ...args) => this._send(connector, method, args),
      emit: (method, ...args) => void this._send(connector, method, args).catch(e => {}),
      dispose: () => {
        connector.disposed = true;
        for (const own of connector.owns.values())
          own.dispose();
        connector.owns.clear();
      },
    };
  }

  _connectorOn(endpoint, connector) {
    // A connector that lives as long as the page's handler must not keep the roots that ended.
    for (const used of [...connector.owns.keys()]) {
      if (used.gone) {
        connector.owns.delete(used);
      }
    }
    let own = connector.owns.get(endpoint);
    if (!own) {
      own = endpoint.channel.connect(connector.namespace);
      connector.owns.set(endpoint, own);
    }
    return own;
  }

  async _send(connector, method, args) {
    if (connector.disposed)
      throw new Error(`ERROR: connector for "${connector.namespace}" is already disposed! Cannot send "${method}"`);
    const namespace = connector.namespace;
    // A worker's namespace is its id: it goes to the root that holds the worker.
    if (namespace !== '' && namespace !== 'page') {
      if (!this._workerRoot.has(namespace))
        throw new Error('Failed to find worker with id = ' + namespace);
      return this._sendToRoot(connector, this._workerRoot.get(namespace), method, args);
    }
    routeOf(method, args[0]);   // a method with no route is refused before anything else
    if (!ROUTES[method].retryOnRootGone)
      return this._dispatch(connector, method, args, null);
    // Asked again while the root it went to is gone and the frame is still there: the route is read anew
    // each time, so the command goes to the root that holds the frame now.
    for (let attempts = 0;;) {
      const used = {endpoint: null};
      try {
        return await this._dispatch(connector, method, args, used);
      } catch (e) {
        if (!used.endpoint || !used.endpoint.gone || ++attempts > MAX_RETRY_ATTEMPTS)
          throw e;
        await new Promise(resolve => this._nextTask(resolve));
      }
    }
  }

  // `used`, when given, is told the endpoint the command was handed to.
  async _dispatch(connector, method, args, used) {
    const namespace = connector.namespace;
    const params = args[0];
    const route = routeOf(method, params);
    switch (route.kind) {
      case 'broadcast':
        return this.broadcast(namespace, method, params);
      case 'ctx':
        return this._sendToRoot(connector, this.contextRoot(route.id), method, args, used);
      case 'frame': {
        const rootId = await this._rootKnown(() => this.rootOf(route.id), route.id);
        if (method === 'adoptNode' && params.executionContextId !== undefined && this.contextRoot(params.executionContextId) !== rootId)
          return {remoteObject: null};
        const result = await this._sendToRoot(connector, rootId, method, args, used);
        if (method === 'armLanding' && result && result.token) {
          const muxToken = ++this._nextToken;
          // The process of the root travels with the landing: the acks of one event come from every root of the process
          // that handled it, and the page handler tells the ack of the owner from that of a root next to it by the process.
          this._armed.set(muxToken, result.pid === undefined ? {rootId, rootToken: result.token} : {rootId, rootToken: result.token, pid: result.pid});
          return {...result, token: muxToken};
        }
        return result;
      }
      case 'parentOf': {
        const child = this._pageTarget.frameIdToBrowsingContext(route.id);
        if (!child || !child.parent)
          throw new Error('Failed to find frame with id = ' + route.id);
        const rootId = await this._rootKnown(() => {
          const current = this._pageTarget.frameIdToBrowsingContext(route.id);
          if (!current || !current.parent)
            throw new Error('Failed to find frame with id = ' + route.id);
          return this.frameRootOf(current.parent);
        }, route.id);
        return this._sendToRoot(connector, rootId, method, args, used);
      }
      case 'main':
        return this._sendToRoot(connector, this.mainRootId(), method, args, used);
    }
    throw new Error('ContentMux: unknown kind of route ' + route.kind + ' for ' + method);
  }

  // The root of a frame, once it is known: `look()` answers null while the window global of a context in navigation is
  // not there. Nothing has been sent yet, so the wait is for every command; it ends with the error that says why.
  async _rootKnown(look, frameId) {
    for (let attempts = 0;; attempts++) {
      const rootId = look();
      if (rootId !== null)
        return rootId;
      if (attempts >= ROOT_UNKNOWN_ATTEMPTS)
        throw new Error('root of frame ' + frameId + ' unknown, retry');
      await this._wait(ROOT_UNKNOWN_WAIT_MS);
    }
  }

  _sendToRoot(connector, rootId, method, args, used) {
    const endpoint = this._endpointToSend(rootId);
    traceMux('mux', 'route', {name: this._name, namespace: connector.namespace, method, rootId, hasActor: !!endpoint.actor, ready: endpoint.channel.isReady ? endpoint.channel.isReady() : undefined});
    if (used)
      used.endpoint = endpoint;
    return this._connectorOn(endpoint, connector).send(method, ...args);
  }

  // To one root, past the routing.
  sendTo(rootId, namespace, method, params) {
    return this._connectorOn(this._endpointToSend(rootId), {namespace, disposed: false, owns: new Map()}).send(method, params);
  }

  // To every root that has an actor. A root without one is sent nothing, and is not left behind: what a broadcast
  // declares (init scripts, bindings, the settings of the context, the file chooser) is in the shared data before it
  // is sent, and the agents of a root read the shared data when they are born AND each time their channel becomes
  // ready (SimpleChannel.onReady, content/main.js), before any command. The parent binds a root after its agents were
  // born, so what was declared in between reaches them at the bind.
  // Settled when all answered; it fails only if every root refused.
  async broadcast(namespace, method, params) {
    const endpoints = [...this._endpoints.values()].filter(endpoint => endpoint.actor);
    if (!endpoints.length)
      return undefined;
    const answers = await Promise.allSettled(
        endpoints.map(endpoint => endpoint.channel.connect(namespace).send(method, params)));
    if (answers.every(answer => answer.status === 'rejected'))
      throw answers[0].reason;
    return undefined;
  }

  // ---- receiving ------------------------------------------------------------------------------

  // `handlers[name](payload, {rootId})` for what any root says in `namespace`. Returns what undoes it.
  register(namespace, handlers) {
    if (this._registrations.has(namespace))
      throw new Error('ERROR: double-register for namespace ' + namespace);
    this._registrations.set(namespace, handlers);
    for (const endpoint of this._endpoints.values())
      this._installFanIn(endpoint, namespace, handlers);
    return () => this._unregister(namespace);
  }

  _unregister(namespace) {
    if (!this._registrations.delete(namespace))
      return;
    for (const endpoint of this._endpoints.values())
      endpoint.channel.unregister(namespace);
  }

  _installFanIn(endpoint, namespace, handlers) {
    const wrapped = {};
    for (const name of Object.keys(handlers))
      wrapped[name] = payload => this._onEvent(name, payload, endpoint.rootId, handlers);
    endpoint.channel.register(namespace, wrapped);
  }

  // The root that holds a frame now, read from the parent: the window global of the frame's browsing context is the one
  // the parent has committed, whatever order the channels of the roots delivered their messages in. Null while it is not
  // known (no browsing context, no window global yet): the caller then goes by the order of arrival.
  _trueRootOfFrame(frameId) {
    try {
      const browsingContext = this._pageTarget.frameIdToBrowsingContext(frameId);
      return browsingContext ? this.frameRootOf(browsingContext) : null;
    } catch (e) {
      return null;
    }
  }

  // True when `rootId` says something about a frame that the parent has in another root: what a root announced between
  // two actors stays in its buffer until the thread of that process takes READY, so an announcement of the process the
  // frame left (the about:blank of an iframe that went to a site of its own) can come after the ones of the process that
  // holds it now, and the order of arrival says the wrong root.
  _isStaleFor(frameId, rootId) {
    if (frameId === undefined)
      return false;
    const trueRoot = this._trueRootOfFrame(frameId);
    return trueRoot !== null && trueRoot !== rootId;
  }

  _onEvent(name, payload, rootId, handlers) {
    const endpoint = this._endpoints.get(rootId);
    if (endpoint && DOCUMENT_NEWS.has(name) && payload?.innerWindowId === endpoint.untold)
      endpoint.untold = null;
    if (endpoint && name === 'frameKnown') {
      // A root says a frame is here when it starts, before its contexts and before the commit of the frame's
      // document reaches the client: the contexts the frame has in the other roots are of the document it leaves, and
      // end first. The client keeps the context it was told of until it is told it ended, so one left alive here is
      // one it may evaluate in. They end through the handlers of the page, not through the ones of the frames.
      // A root that does not hold the frame any more (its message came late) ends nothing: the contexts of the root that
      // holds it are the live ones.
      const pageHandlers = this._registrations.get('page');
      if (pageHandlers && payload && payload.frameId !== undefined && !this._isStaleFor(payload.frameId, rootId))
        this._endContextsOfTheFrameInOtherRoots({auxData: {frameId: payload.frameId}}, rootId, pageHandlers);
    } else if (endpoint && name === 'runtimeExecutionContextCreated') {
      // A context announced for a frame the parent has in another root is an old one: it is neither kept nor forwarded, and
      // it does not end the contexts of the root that holds the frame.
      if (this._isStaleFor(payload.auxData && payload.auxData.frameId, rootId)) {
        endpoint.staleContexts.add(payload.executionContextId);
        return undefined;
      }
      this._endContextsOfTheFrameInOtherRoots(payload, rootId, handlers);
      this._contexts.set(payload.executionContextId, {id: payload.executionContextId, auxData: payload.auxData, rootId});
      endpoint.contexts.add(payload.executionContextId);
    } else if (endpoint && name === 'runtimeExecutionContextDestroyed') {
      // The end of a context that was not forwarded is not forwarded. It is decided by what this root announced, never by
      // the root of the frame at the moment of the end: that one can have changed again by then.
      if (endpoint.staleContexts.delete(payload.executionContextId))
        return undefined;
      this._forgetContext(payload.executionContextId);
    } else if (endpoint && name === 'runtimeExecutionContextsCleared') {
      return this._onContextsCleared(endpoint, payload, handlers);
    } else if (endpoint && name === 'pageWorkerCreated') {
      this._workerRoot.set(payload.workerId, rootId);
      endpoint.workers.add(payload.workerId);
    } else if (endpoint && name === 'pageWorkerDestroyed') {
      this._workerRoot.delete(payload.workerId);
      endpoint.workers.delete(payload.workerId);
    }
    return handlers[name](payload, {rootId});
  }

  // A frame is in one process at a time. A root that announces a context for a frame says the frame is there now, so
  // the contexts the frame still has in another root are the ones of the process it left (a local iframe that went to a
  // site of its own, or came back), which nothing else would end before the frame is detached.
  _endContextsOfTheFrameInOtherRoots(payload, rootId, handlers) {
    const frameId = payload.auxData && payload.auxData.frameId;
    if (frameId === undefined)
      return;
    for (const context of [...this._contexts.values()]) {
      if (context.rootId === rootId || !context.auxData || context.auxData.frameId !== frameId)
        continue;
      this._forgetContext(context.id);
      handlers.runtimeExecutionContextDestroyed({executionContextId: context.id}, {rootId: context.rootId});
    }
  }

  _forgetContext(executionContextId) {
    const context = this._contexts.get(executionContextId);
    if (!context)
      return;
    this._contexts.delete(executionContextId);
    const endpoint = this._endpoints.get(context.rootId);
    if (endpoint)
      endpoint.contexts.delete(executionContextId);
  }

  // A root dropped the contexts it announced. The client drops everything on this event, so the main
  // root's is forwarded and the contexts of the others are announced again at once; a root that is not
  // the main one only loses its own.
  //
  // The agents of a root say this when they start over (new agents in a process, a document restored from the
  // back-forward cache) and then say again the workers they hold: the old agents may have died without saying
  // that a worker ended, so the workers this root announced before are ended here, or they would stay in
  // `_workerRoot` and in the handler for good. A document that went into the cache ended its workers at its
  // pagehide (PageAgent.enterCache): there is nothing left to end here at its restore, so no worker ends twice.
  _onContextsCleared(endpoint, payload, handlers) {
    const {rootId} = endpoint;
    this._endWorkersOf(endpoint, handlers);
    if (endpoint.isMain) {
      for (const id of [...endpoint.contexts])
        this._forgetContext(id);
      const result = handlers.runtimeExecutionContextsCleared(payload, {rootId});
      for (const context of this._contexts.values()) {
        const owner = this._endpoints.get(context.rootId);
        if (owner && !owner.isMain)
          handlers.runtimeExecutionContextCreated({executionContextId: context.id, auxData: context.auxData}, {rootId: context.rootId});
      }
      return result;
    }
    for (const id of [...endpoint.contexts]) {
      this._forgetContext(id);
      handlers.runtimeExecutionContextDestroyed({executionContextId: id}, {rootId});
    }
    return undefined;
  }
}
