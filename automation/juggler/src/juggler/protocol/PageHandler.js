/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";

const {Helper, EventWatcher} = ChromeUtils.importESModule('resource://gre/modules/juggler/Helper.js');
const {NetUtil} = ChromeUtils.importESModule('resource://gre/modules/NetUtil.sys.mjs');
const {NetworkObserver, PageNetwork} = ChromeUtils.importESModule('resource://gre/modules/juggler/NetworkObserver.js');
const {PageTarget} = ChromeUtils.importESModule('resource://gre/modules/juggler/TargetRegistry.js');
const {StrokeBirth} = ChromeUtils.importESModule('resource://gre/modules/juggler/StrokeBirth.js');
const {FrameLifecycle} = ChromeUtils.importESModule('resource://gre/modules/juggler/FrameLifecycle.js');
const {FrameNavigations} = ChromeUtils.importESModule('resource://gre/modules/juggler/FrameNavigations.js');
const {setTimeout, clearTimeout} = ChromeUtils.importESModule('resource://gre/modules/Timer.sys.mjs');
// A diagnostic trace, off unless the parent's environment asks for it (Trace.js). Tolerant: a file loaded
// where there is no Gecko (a node test) traces nothing.
let tracePageHandler = () => {};
try {
  const tracePageHandlerModule = ChromeUtils.importESModule('resource://gre/modules/juggler/Trace.js');
  if (tracePageHandlerModule && typeof tracePageHandlerModule.trace === 'function')
    tracePageHandler = (...args) => { try { tracePageHandlerModule.trace(...args); } catch (e) {} };
} catch (e) {}

const Cc = Components.classes;
const Ci = Components.interfaces;
const Cu = Components.utils;
const XUL_NS = 'http://www.mozilla.org/keymaster/gatekeeper/there.is.only.xul';
const helper = new Helper();

// Events that wait for a frame the client does not know yet: past this many the next ones are dropped.
const MAX_EVENTS_BEFORE_FRAME = 1000;
// How long Page.screenshot tries again an error of drawSnapshot (a document in navigation throws one) before it
// throws it. An estimate, to be read against the bench.
const SNAPSHOT_RETRY_MS = 5000;
// How long a release waits for the popup its press opened (a select dropdown) to say `popupshown`. The popup says it
// after its first layout, one refresh away; a popup that never says it must not stop the input, so the wait ends here and
// the release goes on, with a line in the log.
const POPUP_SHOWN_WAIT_MS = 1000;

/* STEALTHFOX_HUMANIZE_HOOK v1
 *
 * Expands `mousemove` dispatched by the Juggler into a Bezier trajectory
 * with ~10 ms between intermediate waypoints, so that high-level Playwright
 * actions (page.click, page.hover, locator.click, drag, ...) produce
 * human-like cursor motion instead of a teleport.
 *
 * Gated on the pref `stealthfox.humanize` (bool). Fine-tuning via
 *   stealthfox.humanize.maxTime  (char, seconds, default "1.5")
 *   stealthfox.humanize.stepMs   (int,  ms,      default 10)
 *
 * Algorithm: 2 random knots offset by +/-80 px, Bernstein/Bezier curve
 * sampled at max(4, length^0.25 * 20) points, Gaussian jitter on
 * intermediate Y, ease-out-quad tween.
 *
 * Every number above is a constant, so the shape is identical for every
 * movement of every install. That is an invariant, and it is why the
 * per-session generator lives in the wrapper now: see the wrapper's
 * _motion.py. This path stays as the fallback.
 */
const _stealthfoxHumanize = {
  _factorial(n) { let r = 1; for (let i = 2; i <= n; i++) r *= i; return r; },
  _binom(n, k) { return this._factorial(n) / (this._factorial(k) * this._factorial(n - k)); },
  _bern(t, i, n) { return this._binom(n, i) * Math.pow(t, i) * Math.pow(1 - t, n - i); },
  _bez(t, pts) {
    let x = 0, y = 0; const n = pts.length - 1;
    for (let i = 0; i <= n; i++) {
      const b = this._bern(t, i, n);
      x += pts[i][0] * b;
      y += pts[i][1] * b;
    }
    return [x, y];
  },
  _curve(nPts, pts) {
    const out = [];
    if (nPts < 2) nPts = 2;
    for (let i = 0; i < nPts; i++) out.push(this._bez(i / (nPts - 1), pts));
    return out;
  },
  _easeOut(t) { return -t * (t - 2); },
  _gauss(mu, sigma) {
    const u = 1 - Math.random(), v = Math.random();
    return mu + sigma * Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v);
  },
  trajectory(fromX, fromY, toX, toY, maxTimeS) {
    const left = Math.min(fromX, toX) - 80;
    const right = Math.max(fromX, toX) + 80;
    const down = Math.min(fromY, toY) - 80;
    const up = Math.max(fromY, toY) + 80;
    const knots = [
      [left + Math.random() * (right - left), down + Math.random() * (up - down)],
      [left + Math.random() * (right - left), down + Math.random() * (up - down)],
    ];
    const ctrl = [[fromX, fromY], ...knots, [toX, toY]];
    const mid = Math.max(Math.abs(fromX - toX), Math.abs(fromY - toY), 2) | 0;
    const curve = this._curve(mid, ctrl);
    for (let i = 1; i < curve.length - 1; i++) {
      if (Math.random() < 0.5) curve[i][1] += Math.round(this._gauss(0, 1));
    }
    let total = 0;
    for (let i = 1; i < curve.length; i++) {
      const dx = curve[i][0] - curve[i - 1][0];
      const dy = curve[i][1] - curve[i - 1][1];
      total += Math.sqrt(dx * dx + dy * dy);
    }
    // The ceiling on the step count is DERIVED from the cadence rather than
    // repeating it: the `100` that used to sit here was "10 ms per step"
    // written a second time, the same fact as `stepMs` in two places. Raising
    // stepMs while leaving the 100 would have overrun `maxTime` with nothing
    // saying so.
    const maxSteps = Math.max(4, Math.floor((maxTimeS || 1.5) * 1000 / this.stepMs()));
    const target = Math.min(maxSteps, Math.max(4, Math.floor(Math.pow(total, 0.25) * 20)));
    const out = [];
    for (let i = 0; i < target; i++) {
      const t = i / (target - 1);
      const e = this._easeOut(t);
      out.push(curve[Math.min(curve.length - 1, Math.floor(e * (curve.length - 1)))]);
    }
    return out;
  },
  enabled() {
    try { return Services.prefs.getBoolPref('stealthfox.humanize', true); }
    catch (e) { return true; }
  },
  maxTimeS() {
    try { return parseFloat(Services.prefs.getCharPref('stealthfox.humanize.maxTime', '1.5')) || 1.5; }
    catch (e) { return 1.5; }
  },
  stepMs() {
    try { return Services.prefs.getIntPref('stealthfox.humanize.stepMs', 10); }
    catch (e) { return 10; }
  },
};

function hashConsoleMessage(params) {
  return params.location.lineNumber + ':' + params.location.columnNumber + ':' + params.location.url;
}

// A point of a child frame's viewport (width x height, in the child's CSS pixels) in the embedder's pixels:
// `transform` is the content box of the <iframe> as the origin O and the axes Ex, Ey of the child's viewport.
function mapPoint(transform, viewport, {x, y}) {
  if (!viewport.width || !viewport.height)
    throw new Error('Frame has no size');
  const u = x / viewport.width;
  const v = y / viewport.height;
  return {
    x: transform.O.x + u * transform.Ex.x + v * transform.Ey.x,
    y: transform.O.y + u * transform.Ex.y + v * transform.Ey.y,
  };
}

function mapQuad(transform, viewport, quad) {
  return {
    p1: mapPoint(transform, viewport, quad.p1),
    p2: mapPoint(transform, viewport, quad.p2),
    p3: mapPoint(transform, viewport, quad.p3),
    p4: mapPoint(transform, viewport, quad.p4),
  };
}

class WorkerHandler {
  // `contentChannel.connect(workerId)` reaches the root that holds the worker: the mux learns it from the
  // `pageWorkerCreated` that announced the worker, and `register(workerId, ...)` is the fan-in from every root.
  constructor(session, contentChannel, workerId, frameId) {
    this._session = session;
    this._contentWorker = contentChannel.connect(workerId);
    this._workerConsoleMessages = new Set();
    this._workerId = workerId;
    // The frame the worker belongs to: its end ends the worker (PageHandler._onFrameDetached).
    this._frameId = frameId;

    const emitWrappedProtocolEvent = eventName => {
      return params => {
        this._session.emitEvent('Page.dispatchMessageFromWorker', {
          workerId,
          message: JSON.stringify({method: eventName, params}),
        });
      }
    }

    this._eventListeners = [
      contentChannel.register(workerId, {
        runtimeConsole: (params) => {
          this._workerConsoleMessages.add(hashConsoleMessage(params));
          emitWrappedProtocolEvent('Runtime.console')(params);
        },
        runtimeExecutionContextCreated: emitWrappedProtocolEvent('Runtime.executionContextCreated'),
        runtimeExecutionContextDestroyed: emitWrappedProtocolEvent('Runtime.executionContextDestroyed'),
      }),
    ];
  }

  async sendMessage(message) {
    const [domain, method] = message.method.split('.');
    if (domain !== 'Runtime')
      throw new Error('ERROR: can only dispatch to Runtime domain inside worker');
    const result = await this._contentWorker.send(method, message.params);
    this._session.emitEvent('Page.dispatchMessageFromWorker', {
      workerId: this._workerId,
      message: JSON.stringify({result, id: message.id}),
    });
  }

  dispose() {
    this._contentWorker.dispose();
    helper.removeListeners(this._eventListeners);
  }
}

export class PageHandler {
  constructor(target, session, contentChannel) {
    this._session = session;
    this._contentChannel = contentChannel;
    this._contentPage = contentChannel.connect('page');
    this._workers = new Map();

    this._pageTarget = target;
    // The order and the births of the input of this page that this process delivers ([B299] [B301]): the mouse and
    // the wheel; the keys have theirs in the content process, which delivers them. Made at the first command.
    this._inputGateOfPage = null;
    // The frameLoaders whose document has been seen painted (_awaitFirstPaint), emptied by each new document of the top.
    this._paintedFrameLoaders = new WeakSet();
    this._pageNetwork = PageNetwork.forPageTarget(target);

    const emitProtocolEvent = eventName => {
      return (...args) => this._session.emitEvent(eventName, ...args);
    }
    const emitFrameKeyedEvent = eventName => {
      return payload => this._emitFrameKeyed(eventName, payload, payload.frameId);
    }

    this._isDragging = false;
    // The popup that opened (`popupshowing`) between the press of this gesture and its release, and the call that
    // stops the watching for it (_watchPopupOpenedByPress).
    this._popupOfPress = null;
    this._popupWatch = null;
    // Whether the drag door has sent this gesture's `dragenter`: the platform's drop target sends one before the
    // first `dragover` of a session, and one only.
    this._dragEntered = false;
    // The buttons the drag's last move held: the buttons of its events, and of the exit of a cancel.
    this._dragButtons = 0;
    // The watcher that notices a drag being born lives as long as the GESTURE -
    // from the press to the release - not as long as one dispatch call. See
    // `_adoptDragSessionIfStarted` for why that distinction is the whole bug.
    this._dragGestureWatcher = null;
    this._lastMousePosition = { x: 0, y: 0 };
    // By physical key, the root that took its keydown (see Page.dispatchKeyEvent).
    this._keyRoots = new Map();

    // Frames the client has been told of. Never emptied, so an event that comes late for a frame that is
    // gone is still delivered, as it always was.
    this._reportedFrameIds = new Set();
    // Browsing contexts of this page that went before the client ever heard of them (`framedropped`): what still
    // comes for them is not kept, or it would rebuild the queues and maps that were just emptied.
    this._droppedFrameIds = new Set();
    // The navigations of the page's frames: ids, started, committed, aborted, from the parent's own view of them.
    this._frameNavigations = new FrameNavigations(this._onFrameNavigationEvent.bind(this));
    // The replies of the client's loads that wait for the end of the navigations still to be told (_replyAfterEnds).
    this._repliesHeld = new Set();
    // Announced and not detached yet: a frame is announced once, whoever tells (the parent's FrameLifecycle,
    // or the content process, which still does).
    this._liveFrameIds = new Set();
    this._heldBackFrames = new Map();             // frameId -> {frameId, parentFrameId}, attached while their parent navigates
    this._parentOfFrame = new Map();              // frameId -> parentFrameId, for the frames announced
    // What belongs to a frame the client does not know yet, in the order it came: its network events and its
    // execution contexts (created and destroyed together, so a destroyed never leaves before its created).
    this._frameEventsBeforeFrame = new Map();     // frameId -> [{protocolEventName, payload}]
    this._contextFrame = new Map();               // executionContextId -> frameId
    this._contextsOfFrame = new Map();            // frameId -> Set<executionContextId>
    // The workers the client is not told of yet, because it does not know their frame (the frames below a document
    // that commits are dropped by the client until the parent announces them again) or because a document restored
    // from the back-forward cache is still being said. A worker is told after its frame and after the contexts of
    // the restored document are cleared.
    this._workersNotToldYet = new Map();          // workerId -> {frameId, url}
    this._restoreBeingSaid = false;

    // `Page.ready` protocol event is emitted whenever page has completed initialization, e.g.
    // finished all the transient navigations to the `about:blank`.
    //
    // We'd like to avoid reporting meaningful events before the `Page.ready` since they are likely
    // to be ignored by the protocol clients.
    this._isPageReady = false;

    this._pageEventSink = {};
    helper.decorateAsEventEmitter(this._pageEventSink);

    this._pendingEventWatchers = new Set();
    // The renderer's acks of the mouse events, from every root of the page: ids only grow, so "has event N
    // been handled" is "is the largest acked id at least N". And the verdicts the owner roots pushed with them.
    this._lastHitEventId = 0;
    // The ids of the mouse events THIS page sent and has not seen acked. The ack is notified in whichever content
    // process handled the event, by an observer of the whole process, and a process holds the documents of more than
    // one page: the acks of another page's events (ids come from one counter) are not this page's.
    this._ownEventIds = new Set();
    // The own events that have been acked, and the processes that acked each: the ack is notified in every root of the
    // process that handled the event, so the roots that did not get it ack it too, and the owner's ack can come after.
    this._ackedEvents = new Map();
    this._hitWaiters = new Set();
    // The ids of mouse events the parent handled in the browser window and did not forward to the content process
    // (an open popup takes the event): no content ack will come for them. Filled by the parent's own notification of
    // the ack ("<type> <id> chrome"), which runs inside the dispatch, before the id is known to `_ownEventIds`, so it
    // keeps every id it is told and is read by the ids this page sent.
    this._chromeHandledEvents = new Set();
    // The record of the last press that arrived (see _pressOnArrival), taken by the release that arrives after it.
    this._lastPress = null;
    // The watch for the paint that follows the rollup of the select dropdown (see _watchRollupOfPress), or null.
    this._rollupPaint = null;
    this._landingVerdicts = new Map();   // rootId + ':' + rootToken -> {id, perType}
    this._eventListeners = [
      helper.on(this._pageTarget, PageTarget.Events.DialogOpened, this._onDialogOpened.bind(this)),
      helper.on(this._pageTarget, PageTarget.Events.DownloadStarted,
          ({frameId}) => this._leaveNavigation(this._frameNavigations.pendingNavigationId(frameId))),
      helper.on(this._pageTarget, PageTarget.Events.ContentDetached,
                this._onContentDetached.bind(this)),
      contentChannel.register('frames', {
        frameNavigationStarted: p => this._unlessDropped(p.frameId, () => this._frameNavigations.onContentNavigationStarted(p.frameId, p.navigationId), 'frameNavigationStarted', p),
        frameDocumentInserted: p => this._unlessDropped(p.frameId, () => this._onDocumentInserted(p), 'frameDocumentInserted', p),
        frameDocumentRestored: p => this._unlessDropped(p.frameId, () => this._onDocumentRestored(p), 'frameDocumentRestored', p),
        frameKnown: p => this._unlessDropped(p.frameId, () => this._frameNavigations.onFrameKnown(p.frameId, p), 'frameKnown', p),
        frameNavigationAborted: p => this._unlessDropped(p.frameId, () => this._frameNavigations.onNavigationAborted(p.frameId, p.navigationId, p.errorText, p.reporter), 'frameNavigationAborted', p),
      }),
      // The parent decided that a navigation leaves the docShell that started it: what that docShell says of it later is not its end.
      helper.addObserver(this._onNavigationMoved.bind(this), 'juggler-navigation-moved'),
      // The parent ends a load HTTPS-First had upgraded and starts it over in http: the abort of the first names the second.
      helper.addObserver(this._onHttpsFirstFallback.bind(this), 'juggler-navigation-https-first-fallback'),
      helper.addObserver(this._onParentMouseAck.bind(this), 'juggler-mouse-event-hit-renderer'),
      helper.on(this._pageTarget, PageTarget.Events.Crashed, () => {
        this._session.emitEvent('Page.crashed', {});
      }),
      helper.on(this._pageTarget, PageTarget.Events.FrameCrashed, ({ frameId }) => {
        // The process of an iframe crashed: the frame and the frames below it are gone, each as a frame the lifecycle
        // detached (the deepest first: the workers and the contexts of each end, `Page.frameDetached` goes for those the
        // client knows), so the handler keeps nothing of them and the same frame announced again (the iframe navigates
        // anew, same id) is a new one.
        const below = Array.from(this._frameLifecycle.framesBelow(frameId), frame => frame.frameId).reverse();
        for (const id of [...below, frameId])
          this._onFrameDetached(id);
      }),
      helper.on(this._pageTarget, PageTarget.Events.ScreencastFrame, params => {
        this._session.emitEvent('Page.screencastFrame', params);
      }),
      helper.on(this._pageNetwork, PageNetwork.Events.Request, this._handleNetworkEvent.bind(this, 'Network.requestWillBeSent')),
      helper.on(this._pageNetwork, PageNetwork.Events.Response, this._handleNetworkEvent.bind(this, 'Network.responseReceived')),
      helper.on(this._pageNetwork, PageNetwork.Events.RequestFinished, this._handleNetworkEvent.bind(this, 'Network.requestFinished')),
      helper.on(this._pageNetwork, PageNetwork.Events.RequestFailed, this._handleNetworkEvent.bind(this, 'Network.requestFailed')),
      contentChannel.register('page', {
        pageBindingCalled: emitProtocolEvent('Page.bindingCalled'),
        pageEventFired: emitFrameKeyedEvent('Page.eventFired'),
        pageFileChooserOpened: emitProtocolEvent('Page.fileChooserOpened'),
        pageFrameAttached: this._onFrameSeenByTheParent.bind(this),
        pageFrameDetached: ({frameId}) => this._onFrameDetached(frameId),
        pageLinkClicked: emitProtocolEvent('Page.linkClicked'),
        pageReady: this._onPageReady.bind(this),
        pageInputEvent: (event, {rootId}) => this._onPageInputEvent(event, {rootId}),
        pageSameDocumentNavigation: p => {
          this._frameNavigations.onSameDocumentNavigation(p.frameId, p.url);
          this._emitFrameKeyed('Page.sameDocumentNavigation', p, p.frameId);
        },
        pageUncaughtError: emitFrameKeyedEvent('Page.uncaughtError'),
        pageWorkerCreated: this._onWorkerCreated.bind(this),
        pageWorkerDestroyed: this._onWorkerDestroyed.bind(this),
        runtimeConsole: params => {
          const consoleMessageHash = hashConsoleMessage(params);
          for (const worker of this._workers.values()) {
            if (worker._workerConsoleMessages.has(consoleMessageHash)) {
              worker._workerConsoleMessages.delete(consoleMessageHash);
              return;
            }
          }
          this._session.emitEvent('Runtime.console', params);
        },
        runtimeExecutionContextCreated: this._onExecutionContextCreated.bind(this),
        runtimeExecutionContextDestroyed: this._onExecutionContextDestroyed.bind(this),
        runtimeExecutionContextsCleared: this._onExecutionContextsCleared.bind(this),

        webSocketCreated: emitProtocolEvent('Page.webSocketCreated'),
        webSocketOpened: emitProtocolEvent('Page.webSocketOpened'),
        webSocketClosed: emitProtocolEvent('Page.webSocketClosed'),
        webSocketFrameReceived: emitProtocolEvent('Page.webSocketFrameReceived'),
        webSocketFrameSent: emitProtocolEvent('Page.webSocketFrameSent'),
      }),
    ];

    // The last thing the constructor does: the registrations above are in and the sets above exist, so the
    // event of the main frame, the first of the session, finds everything it needs.
    this._frameLifecycle = new FrameLifecycle(target.linkedBrowser());
    // helper.on: the toolkit's EventEmitter calls a listener with the event's name first.
    this._eventListeners.push(
      helper.on(this._frameLifecycle, 'frameattached', this._onFrameSeenByTheParent.bind(this)),
      helper.on(this._frameLifecycle, 'framedetached', ({frameId}) => this._onFrameDetached(frameId)),
      helper.on(this._frameLifecycle, 'framedropped', ({frameId}) => this._dropBufferedFrameEvents(frameId)),
    );
    this._frameLifecycle.start();
  }

  async dispose() {
    this._disposed = true;
    for (const held of this._repliesHeld)
      held.release();
    for (const close of this._closeWaiters || [])
      close();
    // The ready a closed page owed is never told: nobody waits for it.
    this._framesOwingReady?.clear();
    this._frameLifecycle.dispose();
    this._frameEventsBeforeFrame.clear();
    // Each worker has a fan-in registered on the page's mux and a connector: the session that goes leaves none of
    // them, or every reconnection adds a dead one.
    for (const worker of this._workers.values())
      worker.dispose();
    this._workers.clear();
    this._workersNotToldYet.clear();
    this._contentPage.dispose();
    this._hitWaiters.clear();
    this._landingVerdicts.clear();
    this._ackedEvents?.clear();
    for (const watcher of this._pendingEventWatchers)
      watcher.dispose();
    this._dropPopupWatch();
    helper.removeListeners(this._eventListeners);
  }

  // The page is ready for the client AFTER everything its main frame said before: the content process says
  // `frameDocumentInserted` and then `pageReady`, and the commit waits for the frame to be announced (or behind a
  // name or a `load`) in _emitFrameKeyed. `Page.ready` goes the same way, under the key of the main frame the content
  // process names, and is never lost (see _emitFrameKeyed). With no frame named it leaves at once.
  //
  // The parent does not hear the two in that order: `pageReady` and the commit of the main frame are two tasks of the
  // parent, and a page whose document is still being loaded (a popup that opens an address) said `pageReady` before its
  // document came (measured on Windows: `Page.ready` 840.40111, `Page.navigationCommitted` 840.40126), so the client
  // read a url of about:blank. A frame whose navigation is in flight owes its `Page.ready` to the commit of that document:
  // it leaves right after the next commit of the frame, or after the end of the navigation if it ends without one.
  _onPageReady(event) {
    // A page that was closed is told nothing.
    if (this._disposed)
      return;
    const frameId = event && event.frameId;
    if (frameId === undefined) {
      this._leaveForTheClient('Page.ready', undefined);
      return;
    }
    if (this._frameNavigations.pendingNavigationId(frameId) !== undefined) {
      this._readyOwedBy().add(frameId);
      return;
    }
    this._emitFrameKeyed('Page.ready', undefined, frameId);
  }

  // The frames whose `Page.ready` waits for their document. Made on first use.
  _readyOwedBy() {
    if (!this._framesOwingReady)
      this._framesOwingReady = new Set();
    return this._framesOwingReady;
  }

  // `Page.ready` of a frame that owed it, told now (the commit of its document, the end of its navigation, or the frame
  // going), in the order of the frame's events.
  _payReady(frameId) {
    if (this._disposed || !this._framesOwingReady || !this._framesOwingReady.delete(frameId))
      return;
    this._emitFrameKeyed('Page.ready', undefined, frameId);
  }

  // The one exit of the events of a frame towards the client: _emitFrameKeyed, the events that waited for their frame
  // (_onFrameAttached) and what waited behind a name or a `load` all come out here. The page is ready, and the dialogs
  // that were open are told, when `Page.ready` is WRITTEN, not when `pageReady` arrives.
  _leaveForTheClient(protocolEventName, payload) {
    this._session.emitEvent(protocolEventName, payload);
    if (protocolEventName !== 'Page.ready')
      return;
    this._isPageReady = true;
    for (const dialog of this._pageTarget.dialogs())
      this._onDialogOpened(dialog);
  }

  _onDialogOpened(dialog) {
    if (!this._isPageReady)
      return;
    this._session.emitEvent('Page.dialogOpened', {
      dialogId: dialog.id(),
      type: dialog.type(),
      message: dialog.message(),
      defaultValue: dialog.defaultValue(),
    });
  }

  _onWorkerCreated({workerId, frameId, url}) {
    if (this._isDropped(frameId))
      return;
    const worker = new WorkerHandler(this._session, this._contentChannel, workerId, frameId);
    this._workers.set(workerId, worker);
    if (this._clientIsToHearOfFrameFirst(frameId)) {
      this._workersNotToldYet.set(workerId, {frameId, url});
      return;
    }
    this._emitFrameKeyed('Page.workerCreated', {workerId, frameId, url}, frameId);
  }

  // The client heard of this frame and has dropped it since (a commit above it), or a restore is being said and the
  // frame comes before the worker in what is said: the worker waits.
  _clientIsToHearOfFrameFirst(frameId) {
    if (frameId === undefined)
      return false;
    if (this._restoreBeingSaid)
      return true;
    return this._reportedFrameIds.has(frameId) && !this._liveFrameIds.has(frameId);
  }

  // The workers that waited, whose frame the client knows now, in the order they came.
  _tellWorkersNotToldYet() {
    for (const [workerId, {frameId, url}] of [...this._workersNotToldYet]) {
      if (frameId !== undefined && !this._liveFrameIds.has(frameId))
        continue;
      this._workersNotToldYet.delete(workerId);
      this._session.emitEvent('Page.workerCreated', {workerId, frameId, url});
    }
  }

  _onWorkerDestroyed({workerId}) {
    const worker = this._workers.get(workerId);
    if (!worker)
      return;
    this._workers.delete(workerId);
    worker.dispose();
    // The client was never told of it: nothing to end for it.
    if (this._workersNotToldYet.delete(workerId))
      return;
    this._session.emitEvent('Page.workerDestroyed', {workerId});
  }

  // The parent says a request, the process of the document that issued it says that document's commit, and nothing orders
  // the two: a process new to the page keeps what it says until its channel is ready, and by then the document may have
  // loaded and navigated. A navigation the page starts from a document the client was not told of waits for a barrier to
  // that frame, answered after the commit, with what follows of its requests. Never one the client has to decide
  // (`isIntercepted`) or asked for (`_clientNavigates`): a page busy in a script answers no barrier, and those must go on.
  _handleNetworkEvent(protocolEventName, eventDetails, frameId) {
    if (this._isDropped(frameId))
      return this._tellNetworkEvent(protocolEventName, eventDetails, frameId);
    const held = this._heldRequests().get(frameId);
    const navigation = protocolEventName === 'Network.requestWillBeSent' && !!eventDetails.navigationId;
    if (navigation) {
      const client = this._clientNavigates === frameId ||
          (this._clientNavigates === '*' && String(frameId).startsWith('mainframe-'));
      if (client) {
        this._clientNavigates = undefined;
        this._leaveNavigation(eventDetails.navigationId);
      }
      if (!client && this._clientNavigates !== '*' && !eventDetails.isIntercepted) {
        if (held)
          return this._holdRequest(held, protocolEventName, eventDetails);
        const document = this._pageTarget?.frameIdToBrowsingContext?.(frameId)?.currentWindowGlobal;
        if (document && !document.isInitialDocument && this._toldDocuments().get(frameId) !== document.innerWindowId)
          return this._holdRequestsBehindCommit(frameId, document.innerWindowId, protocolEventName, eventDetails);
      }
      // Told at once: what was held of an older navigation of the frame leaves first, or it would replace this one.
      this._releaseHeldRequests(frameId);
    } else if (held && held.requests.has(eventDetails.requestId)) {
      return this._holdRequest(held, protocolEventName, eventDetails);
    }
    this._tellNetworkEvent(protocolEventName, eventDetails, frameId);
  }

  _heldRequests() {
    if (!this._heldRequestsOfFrame)
      this._heldRequestsOfFrame = new Map();
    return this._heldRequestsOfFrame;
  }

  _holdRequest(held, protocolEventName, eventDetails) {
    held.requests.add(eventDetails.requestId);
    held.events.push([protocolEventName, eventDetails]);
  }

  _holdRequestsBehindCommit(frameId, innerWindowId, protocolEventName, eventDetails) {
    const held = {innerWindowId, requests: new Set(), events: []};
    this._heldRequests().set(frameId, held);
    this._holdRequest(held, protocolEventName, eventDetails);
    const release = barrier => {
      if (this._disposed || this._heldRequests().get(frameId) !== held)
        return;
      // All the process had to say of the document has arrived (as in _afterTheCommitsBelow).
      if (barrier && barrier.documentInserted !== false)
        this._toldDocuments().set(frameId, innerWindowId);
      this._releaseHeldRequests(frameId);
    };
    // Refused (the process is gone), nothing of the document is on its way either.
    this._barrierOfEveryProcess(frameId).then(release, () => release());
  }

  // The barrier of the process that holds the frame now, settled once the ones it replaced for that root have said all
  // they had to (ContentMux.departed): the new one knows nothing of a document of theirs.
  _barrierOfEveryProcess(frameId) {
    const afterTheDeparted = settle => {
      const left = this._contentChannel.departed?.(frameId);
      return left ? left.then(settle) : settle();
    };
    return this._contentPage.send('barrier', {frameId}).then(
        answer => afterTheDeparted(() => answer),
        error => afterTheDeparted(() => { throw error; }));
  }

  _releaseHeldRequests(frameId) {
    const held = this._heldRequests().get(frameId);
    if (!held)
      return;
    this._heldRequests().delete(frameId);
    for (const [protocolEventName, eventDetails] of held.events)
      this._tellNetworkEvent(protocolEventName, eventDetails, frameId);
  }

  _onDocumentInserted({frameId, url, name, navigationId, innerWindowId}) {
    this._aroundCommit(frameId, navigationId, innerWindowId,
        () => this._frameNavigations.onDocumentInserted(frameId, url, name, navigationId, innerWindowId));
  }

  _onDocumentRestored({frameId, url, name, innerWindowId}) {
    this._aroundCommit(frameId, undefined, innerWindowId,
        () => this._frameNavigations.onDocumentRestored(frameId, url, name, innerWindowId));
  }

  // A commit ends the wait for it too. The document that was waited for is told before what is held; another one comes
  // from a navigation whose request is held (it went to another process, and the barrier follows the new root), so what
  // is held leaves first, or that commit would find no navigation and the request would open one already over. A process
  // that changed does not know the navigation it commits: its document is told apart by the window global the commit is
  // of.
  _aroundCommit(frameId, navigationId, innerWindowId, tell) {
    const held = this._heldRequests().get(frameId);
    if (!held)
      return tell();
    const another = navigationId ? held.events.some(([, details]) => details.navigationId === navigationId)
        : (innerWindowId ?? this._pageTarget.frameIdToBrowsingContext(frameId)?.currentWindowGlobal?.innerWindowId) !==
            held.innerWindowId;
    if (another)
      this._releaseHeldRequests(frameId);
    tell();
    this._releaseHeldRequests(frameId);
  }

  _tellNetworkEvent(protocolEventName, eventDetails, frameId) {
    if (protocolEventName === 'Network.requestWillBeSent' && eventDetails.navigationId)
      tracePageHandler('page-handler', 'Network.requestWillBeSent of a document', {frameId, navigationId: eventDetails.navigationId, url: eventDetails.url, dropped: this._isDropped(frameId)});
    if (protocolEventName === 'Network.requestFailed')
      tracePageHandler('page-handler', 'Network.requestFailed', {frameId, navigationId: eventDetails.navigationId, errorCode: eventDetails.errorCode, documentResponded: !!eventDetails.documentResponded, dropped: this._isDropped(frameId)});
    if (this._isDropped(frameId))
      return;
    // A document request tells the navigation it belongs to before the request itself is told.
    if (protocolEventName === 'Network.requestWillBeSent' && eventDetails.navigationId)
      this._frameNavigations.onDocumentRequest(frameId, eventDetails.navigationId, eventDetails.url);
    if (protocolEventName === 'Network.requestFailed') {
      // The last request of a document's navigation failed: the request is told as it is, then the navigation ends with
      // it, or, cut after its response had begun, once the barrier says nothing of its document is still on its way.
      // `navigationId`, `documentResponded` and `documentEnded` are the registry's, not the client's.
      const {navigationId, documentResponded, documentEnded, ...failure} = eventDetails;
      this._emitFrameKeyed(protocolEventName, failure, frameId);
      if (navigationId && this._frameNavigations.onDocumentRequestFailed(frameId, navigationId, failure.errorCode, !!documentResponded))
        this._confirmCut(frameId, navigationId);
      this._onDocumentRequestEnded(frameId, documentEnded);
      return;
    }
    if (protocolEventName === 'Network.requestFinished') {
      const {documentEnded, ...finished} = eventDetails;
      this._emitFrameKeyed(protocolEventName, finished, frameId);
      this._onDocumentRequestEnded(frameId, documentEnded);
      return;
    }
    this._emitFrameKeyed(protocolEventName, eventDetails, frameId);
  }

  // The last request of a document's navigation ended otherwise than cut (`documentEnded`, NetworkObserver): a cut the
  // content process told meanwhile is held behind the barrier, as the parent's own (FrameNavigations.onDocumentRequestEnded).
  _onDocumentRequestEnded(frameId, navigationId) {
    if (!navigationId)
      return;
    tracePageHandler('page-handler', 'document request ended', {frameId, navigationId});
    if (this._frameNavigations.onDocumentRequestEnded(frameId, navigationId))
      this._confirmCut(frameId, navigationId);
  }

  // A held cut (FrameNavigations.onDocumentRequestFailed): a request and its answer through the channel of the process
  // that holds the frame now, the same channel its documents come by, so what that process said before is in when the
  // answer is; what the processes it replaced had said is in when they have left (_barrierOfEveryProcess). The mux
  // sends it to the root of the frame and again to the next one when that root goes; a channel that is not ready keeps
  // it and sends it at its READY, after what the process queued. Refused (no root, the page closing), nothing is on its
  // way either: the cut is confirmed all the same.
  _confirmCut(frameId, navigationId) {
    const confirm = how => () => {
      tracePageHandler('page-handler', '_confirmCut ' + how, {frameId, navigationId, disposed: !!this._disposed});
      if (!this._disposed)
        this._frameNavigations.onCutConfirmed(frameId, navigationId);
    };
    tracePageHandler('page-handler', '_confirmCut sent', {frameId, navigationId});
    this._barrierOfEveryProcess(frameId).then(confirm('confirmed'), confirm('refused'));
  }

  // An event of a frame leaves once the client knows the frame; until then it waits, in the order it came.
  // Without a frame it leaves at once.
  _emitFrameKeyed(protocolEventName, payload, frameId) {
    // The `load` of a frame waits for what the processes below it have already said (`_holdLoadBehindBarrier`): the
    // frames below it in other processes are relayed by those processes, the `load` by this frame's, and the channels
    // are not ordered. What the frame says after its `load` waits behind it, in order.
    const behind = this._barrierQueues().get(frameId);
    if (behind) {
      behind.push([protocolEventName, payload]);
      return;
    }
    if (protocolEventName === 'Page.eventFired' && payload && payload.name === 'load' && !this._pastBarrier().has(payload)) {
      const targets = this._framesToAskBelow(frameId);
      if (targets.length) {
        this._holdLoadBehindBarrier(frameId, protocolEventName, payload, targets);
        return;
      }
    }
    if (frameId === undefined || this._reportedFrameIds.has(frameId))
      return this._leaveForTheClient(protocolEventName, payload);
    // The ready of the page is not an event that is dropped with the frame, nor kept out by a full queue: it leaves at once.
    if (this._droppedFrameIds.has(frameId))
      return protocolEventName === 'Page.ready' ? this._leaveForTheClient(protocolEventName, payload) : undefined;
    let queue = this._frameEventsBeforeFrame.get(frameId);
    if (!queue) {
      queue = [];
      this._frameEventsBeforeFrame.set(frameId, queue);
    }
    if (queue.length >= MAX_EVENTS_BEFORE_FRAME) {
      if (protocolEventName === 'Page.ready')
        return this._leaveForTheClient(protocolEventName, payload);
      dump(`WARNING: ${queue.length} events wait for frame ${frameId}, ${protocolEventName} is dropped\n`);
      return;
    }
    queue.push({protocolEventName, payload});
  }

  // frameId -> [[protocolEventName, payload]]: the `load` of a frame waiting for the processes below it, and what the
  // frame said after it. Made on first use.
  _barrierQueues() {
    if (!this._loadsBehindBarrier)
      this._loadsBehindBarrier = new Map();
    return this._loadsBehindBarrier;
  }

  // The `load` payloads that went through their barrier: a `load` re-emitted after it does not wait twice.
  _pastBarrier() {
    if (!this._loadsPastBarrier)
      this._loadsPastBarrier = new WeakSet();
    return this._loadsPastBarrier;
  }

  // One frame to ask for each process (root) below `frameId` that is not the process of `frameId`: the frames below it,
  // announced or held back, whose browsing context is still there. A frame in the root of `frameId` says what it has
  // to say on the channel of that root, in order with the `load`: no round trip. A root that is not known yet keeps
  // each of its frames.
  _framesToAskBelow(frameId) {
    if (frameId === undefined)
      return [];
    const rootOf = id => {
      const browsingContext = this._pageTarget?.frameIdToBrowsingContext?.(id);
      return browsingContext ? {root: this._contentChannel.frameRootOf(browsingContext)} : null;
    };
    const below = [];
    for (const id of this._liveFrameIds) {
      if (id !== frameId && this._isBelow(this._parentOfFrame.get(id), frameId))
        below.push(id);
    }
    for (const [id, held] of this._heldBackFrames) {
      if (id !== frameId && this._isBelow(held.parentFrameId, frameId))
        below.push(id);
    }
    if (!below.length)
      return [];
    const mine = rootOf(frameId);
    const asked = new Set();
    const targets = [];
    for (const id of below) {
      const found = rootOf(id);
      if (!found)
        continue;
      if (found.root !== null) {
        if ((mine && mine.root === found.root) || asked.has(found.root))
          continue;
        asked.add(found.root);
      }
      targets.push(id);
    }
    return targets;
  }

  // The `load` of `frameId` waits until each process below it has answered a barrier: what that process said before
  // (the first document of its frames, which it says before their `load`) has arrived by then, on the same channel
  // and in order. No time is waited for: an answer, a refusal (the root is gone, the frame is gone, the actor was
  // destroyed, the connector is disposed) or the end of the frame ends it. A frame that detaches takes the queue.
  _holdLoadBehindBarrier(frameId, protocolEventName, payload, targets) {
    const queue = [[protocolEventName, payload]];
    this._barrierQueues().set(frameId, queue);
    const asks = targets.map(id => {
      try {
        return this._contentPage.send('barrier', {frameId: id});
      } catch (e) {
        return Promise.reject(e);
      }
    });
    Promise.allSettled(asks).then(() => {
      if (this._disposed || this._barrierQueues().get(frameId) !== queue)
        return;
      this._barrierQueues().delete(frameId);
      this._pastBarrier().add(payload);
      for (const [name, held] of queue)
        this._emitFrameKeyed(name, held, frameId);
    });
  }

  // A browsing context of this page that went without the client ever hearing of it: nothing waits for it.
  _dropBufferedFrameEvents(frameId) {
    // The ready of the page that waited for the frame's document is not lost with it either.
    this._payReady(frameId);
    // A frame the content process told the client of is not dropped: its events leave at once, as they did.
    if (!this._reportedFrameIds.has(frameId))
      this._droppedFrameIds.add(frameId);
    this._heldBackFrames.delete(frameId);
    // The ready of the page that waited for the frame is not lost with it.
    const waiting = this._frameEventsBeforeFrame.get(frameId) || [];
    this._frameEventsBeforeFrame.delete(frameId);
    for (const {protocolEventName, payload} of waiting) {
      if (protocolEventName === 'Page.ready')
        this._leaveForTheClient(protocolEventName, payload);
    }
    this._frameNavigations.forget(frameId);
    this._releaseRepliesOfFrame(frameId);
    this._toldDocuments().delete(frameId);
    for (const contextId of this._contextsOfFrame.get(frameId) || [])
      this._contextFrame.delete(contextId);
    this._contextsOfFrame.delete(frameId);
  }

  // The browsing context of the frame went before the client heard of it, and what comes for it now is late.
  _isDropped(frameId) {
    return frameId !== undefined && this._droppedFrameIds.has(frameId) && !this._reportedFrameIds.has(frameId);
  }

  // `what` and `payload`, when given, are for the trace only: what the content process said, as it arrived and before
  // the filter, and whether the filter dropped it.
  _unlessDropped(frameId, callback, what, payload) {
    const dropped = this._isDropped(frameId);
    if (what)
      tracePageHandler('page-handler', what, {payload, dropped});
    if (!dropped)
      return callback();
  }

  // The parent moves a navigation away from the docShell that started it (DocumentLoadListener::TriggerProcessSwitch).
  // `browsingContext` is that docShell's browsing context, `data` "<load identifier> <child id of its process>". The registry
  // keeps the decision, so that what the docShell says of the navigation afterwards is not taken for its end.
  _onNavigationMoved(browsingContext, topic, data) {
    // The browsing contexts of a page, its frames too, share the browser id.
    const mine = this._pageTarget.linkedBrowser()?.browsingContext;
    if (this._disposed || !mine || browsingContext.browserId !== mine.browserId)
      return;
    const [loadIdentifier, childId] = String(data).split(' ');
    const frameId = helper.browsingContextToFrameId(browsingContext);
    const origin = { browsingContextId: browsingContext.id, childId: +childId };
    if (!browsingContext.parent)
      this._pageTarget.switchGate?.moved(helper.toProtocolNavigationId(loadIdentifier));
    this._unlessDropped(frameId, () => this._frameNavigations.onNavigationMoved(frameId, helper.toProtocolNavigationId(loadIdentifier), origin),
                        'navigationMoved', { frameId, navigationId: helper.toProtocolNavigationId(loadIdentifier), origin });
  }

  // DocumentLoadListener::MaybeHandleLoadErrorWithURIFixup, HTTPS-First branch. `data` is "<load identifier> <load
  // identifier of the fallback>". Said synchronously in the parent, before the abort of the first load can arrive.
  _onHttpsFirstFallback(browsingContext, topic, data) {
    const mine = this._pageTarget.linkedBrowser()?.browsingContext;
    if (this._disposed || !mine || browsingContext.browserId !== mine.browserId)
      return;
    const [navigationId, fallbackNavigationId] = String(data).split(' ').map(id => helper.toProtocolNavigationId(id));
    const frameId = helper.browsingContextToFrameId(browsingContext);
    this._unlessDropped(frameId, () => this._frameNavigations.onHttpsFirstFallback(frameId, navigationId, fallbackNavigationId),
                        'navigationHttpsFirstFallback', { frameId, navigationId, fallbackNavigationId });
  }

  _onExecutionContextCreated(payload) {
    const frameId = payload.auxData ? payload.auxData.frameId : undefined;
    if (this._isDropped(frameId))
      return;
    this._contextFrame.set(payload.executionContextId, frameId);
    let contexts = this._contextsOfFrame.get(frameId);
    if (!contexts) {
      contexts = new Set();
      this._contextsOfFrame.set(frameId, contexts);
    }
    contexts.add(payload.executionContextId);
    this._emitFrameKeyed('Runtime.executionContextCreated', payload, frameId);
  }

  _onExecutionContextDestroyed(payload) {
    // Not a context of ours any more: the frame's detach or a cleared has told the client already.
    if (!this._contextFrame.has(payload.executionContextId))
      return;
    const frameId = this._contextFrame.get(payload.executionContextId);
    this._contextFrame.delete(payload.executionContextId);
    const contexts = this._contextsOfFrame.get(frameId);
    if (contexts)
      contexts.delete(payload.executionContextId);
    // The queue of the frame's created, so a destroyed never leaves before its created.
    this._emitFrameKeyed('Runtime.executionContextDestroyed', payload, frameId);
  }

  _onExecutionContextsCleared(payload) {
    this._contextFrame.clear();
    this._contextsOfFrame.clear();
    // The client drops every context it held on this event: the ones still waiting for their frame are gone too.
    for (const [frameId, queue] of this._frameEventsBeforeFrame)
      this._frameEventsBeforeFrame.set(frameId, queue.filter(event => !event.protocolEventName.startsWith('Runtime.executionContext')));
    this._session.emitEvent('Runtime.executionContextsCleared', payload);
    // The restore of a document says its frames, then its contexts are cleared, then what lives in them is told.
    this._restoreBeingSaid = false;
    this._tellWorkersNotToldYet();
  }

  // What the registry of navigations says, as the protocol's events, gated like the other events of a frame.
  _onFrameNavigationEvent(name, payload, frameId) {
    tracePageHandler('page-handler', '_onFrameNavigationEvent ' + name, {payload, frameId});
    switch (name) {
      case 'navigationstarted':
        this._emitFrameKeyed('Page.navigationStarted', payload, frameId);
        break;
      case 'navigationcommitted':
        this._onNavigationCommitted(payload);
        this._releaseReplies(frameId, payload.navigationId);
        break;
      case 'navigationaborted':
        // A change of process that failed ends its navigation and says nothing else.
        this._pageTarget.switchGate?.aborted(payload.navigationId);
        this._emitFrameKeyed('Page.navigationAborted', payload, frameId);
        this._releaseReplies(frameId, payload.navigationId);
        // The navigation was cut and the document stays: the frames that attached meanwhile are its own, and no commit
        // will tell them. (Not while a newer navigation of the frame is in flight: that one will.)
        if (this._frameNavigations.pendingNavigationId(frameId) === undefined) {
          this._announceHeldBackFramesBelow(frameId);
          this._payReady(frameId);
        }
        break;
      case 'initialloadfailed':
        // A frame refused its first load never fires `DOMContentLoaded` or `load`: whoever waits for them is told.
        for (const eventName of ['DOMContentLoaded', 'load'])
          this._emitFrameKeyed('Page.eventFired', {frameId, name: eventName}, frameId);
        break;
    }
  }

  _onNavigationCommitted(params) {
    const name = this._nameFromTheEmbedder(params.frameId, params.name);
    if (name) {
      // The registry keeps the name the client is told: the frame says it again when its page comes back from the
      // back-forward cache (_reannounceAfterRestore), and the process of the frame cannot say it.
      this._frameNavigations.onCommitNamed(params.frameId, params.navigationId, params.url, name);
      this._commitNow({...params, name});
      return;
    }
    this._commitNow(params);
  }

  // The name of a frame is the name, else the id, of its <iframe> element, which exists only in the process of the
  // embedder: a frame that is the root of its own process cannot say it. The embedder says it when the frame attaches
  // and whenever it changes (PageAgent._watchFrameName), to the parent's actor, before it asks for the frame's load: the
  // parent has the name when the frame's process says its first commit (PageTarget.nameSaidByTheEmbedder).
  // Returns '' when the frame says its own name, or when nobody said one.
  _nameFromTheEmbedder(frameId, name) {
    if (name || typeof frameId !== 'string' || !frameId.startsWith('subframe-'))
      return '';
    const browsingContext = this._pageTarget?.frameIdToBrowsingContext?.(frameId);
    if (!browsingContext || this._contentChannel.frameRootOf(browsingContext) !== browsingContext.id)
      return '';
    return this._pageTarget.nameSaidByTheEmbedder(browsingContext.id);
  }

  // frameId -> the innerWindowId the parent had for the frame when its last commit was told. A frame that detaches
  // takes its entry; a frame a commit above dropped keeps it, for a restore from the cache brings the same document.
  _toldDocuments() {
    if (!this._toldDocumentOfFrame)
      this._toldDocumentOfFrame = new Map();
    return this._toldDocumentOfFrame;
  }

  // The frames below `frameId`, in another process (root), whose document the parent already has and whose process
  // has not said it: the parent learns of a window global before the `load` of its embedder's process can be told
  // that the frame loaded, so a script of the embedder may have seen a document the client was not told of. The
  // initial about:blank is no commit; a frame that is only navigating still has the document that was told.
  _framesWithAnUntoldDocument(frameId) {
    // A page in one process, which is nearly every page, has nothing to order: no walk of its tree.
    if (frameId === undefined || this._contentChannel.hasOnlyTheMainRoot())
      return [];
    const context = this._pageTarget.frameIdToBrowsingContext(frameId);
    if (!context)
      return [];
    const mine = this._contentChannel.frameRootOf(context);
    const untold = [];
    // One walk of the subtree: a lookup by id for each frame would walk the whole tree each time.
    for (const browsingContext of helper.collectAllBrowsingContexts(context)) {
      const id = helper.browsingContextToFrameId(browsingContext);
      const document = browsingContext.currentWindowGlobal;
      if (browsingContext === context || !this._liveFrameIds.has(id) || !document || document.isInitialDocument ||
          this._toldDocuments().get(id) === document.innerWindowId)
        continue;
      // In the process of `frameId` the commit comes on the same channel as the answer, before it.
      if (mine !== null && this._contentChannel.frameRootOf(browsingContext) === mine)
        continue;
      untold.push({frameId: id, innerWindowId: document.innerWindowId});
    }
    return untold;
  }

  // An answer of a script of `executionContextId` waits for the commits the processes below have still to say: a
  // barrier to each of those frames, answered after what that process said before, or refused when it is gone.
  // After it the document counts as told: all its process had to say has arrived, and one the parent discarded
  // (FrameNavigations.onDocumentInserted) is never told, so it would be asked for at every answer. A process that
  // has no root element yet has not had its say: it is asked again.
  async _afterTheCommitsBelow(executionContextId, reply) {
    const frameId = this._contextFrame.get(executionContextId);
    const answer = await reply;
    if (this._disposed)
      return answer;
    const untold = this._framesWithAnUntoldDocument(frameId);
    if (!untold.length)
      return answer;
    const barriers = await Promise.allSettled(untold.map(frame => this._contentPage.send('barrier', {frameId: frame.frameId})));
    barriers.forEach((barrier, i) => {
      if (barrier.value?.documentInserted !== false)
        this._toldDocuments().set(untold[i].frameId, untold[i].innerWindowId);
    });
    return answer;
  }

  _commitNow(params) {
    // `newDocument`: the commit is of a document that replaces the frame's (a navigation's, or one restored from the
    // cache); false for a document the frame is said to have already (FrameNavigations.onFrameKnown), which takes no frame
    // away and releases none. A commit that says nothing is a new document. The client is not told the flag.
    const {newDocument = true, innerWindowId, ...told} = params;
    // The workers of the frames this commit takes away end FIRST. The client drops those frames when the document
    // commits, and the stock client closes the workers of a frame at the commit before it commits (ffPage.ts
    // _onNavigationCommitted); a worker told ended AFTER the commit named a frame the client no longer has. The old
    // process says so itself most of the time (enterCache), so the order was right 29 times in 30 and, when that
    // message was dropped (the new actor was already bound), the release below sent it after the commit.
    if (newDocument)
      this._endWorkersBelow(params.frameId);
    // The document the commit is of, not the one the parent has now: that of a process that was replaced comes after
    // the parent has the next one. A commit that does not say it is of the parent's.
    const document = innerWindowId ??
        this._pageTarget?.frameIdToBrowsingContext?.(params.frameId)?.currentWindowGlobal?.innerWindowId;
    if (document !== undefined)
      this._toldDocuments().set(params.frameId, document);
    // The top has another document, a navigation's or one restored from the cache: a restore can bring back a
    // frameLoader already seen painted, so the next gesture asks again (_awaitFirstPaint).
    if (newDocument && typeof params.frameId === 'string' && params.frameId.startsWith('mainframe-'))
      this._paintedFrameLoaders = new WeakSet();
    try {
      this._emitFrameKeyed('Page.navigationCommitted', told, params.frameId);
      this._payReady(params.frameId);
    } finally {
      // The main frame's id is the browser's: `mainframe-<browserId>`. A subframe's navigation leaves the
      // documents of the page where they are. A session that is gone refuses the event, not the eviction.
      if (typeof params.frameId === 'string' && params.frameId.startsWith('mainframe-'))
        this._pageNetwork?.onMainFrameNavigationCommitted(params.navigationId);
      // A frame that attached while its parent navigated was held back, and is released by the commit of that navigation,
      // not by a commit of the same document said again between its attach and its commit: the new document would
      // then drop it, and nothing would say it again.
      if (newDocument) {
        this._forgetFramesBelow(params.frameId);
        // A document restored from the back-forward cache keeps its frames, in every process. The content process
        // reports the ones it holds (PageAgent._onDocumentRestored); the ones in other processes are known to the
        // parent only, which says them again. A new document has the frames that attached while it was being
        // loaded, which were held back (_onFrameSeenByTheParent); its old frames are not said again.
        if (typeof params.navigationId === 'string' && params.navigationId.startsWith('nav-bfcache-')) {
          this._restoreBeingSaid = true;
          this._reannounceAfterRestore(params.frameId);
        } else
          this._announceHeldBackFramesBelow(params.frameId);
      }
    }
  }

  // The client drops the child frames of a frame when a document commits in it, and tells nobody: they are
  // no longer announced, so a frame that is announced again (the iframes of a document restored from the
  // back-forward cache, the iframes of the document that just committed) is told again.
  // The live frames below a frame, at any depth.
  _liveFramesBelow(frameId) {
    const below = [];
    for (const id of this._liveFrameIds) {
      for (let parent = this._parentOfFrame.get(id); parent !== undefined; parent = this._parentOfFrame.get(parent)) {
        if (parent === frameId) {
          below.push(id);
          break;
        }
      }
    }
    return below;
  }

  // The workers of the frames below a frame end for the client, in the order of the live workers.
  _endWorkersBelow(frameId) {
    const below = new Set(this._liveFramesBelow(frameId));
    if (!below.size)
      return;
    for (const [workerId, worker] of [...this._workers]) {
      if (below.has(worker._frameId))
        this._onWorkerDestroyed({workerId});
    }
  }

  _forgetFramesBelow(frameId) {
    const below = this._liveFramesBelow(frameId);
    for (const id of below) {
      this._liveFrameIds.delete(id);
      this._parentOfFrame.delete(id);
      // The client drops these frames with their contexts, silently. The workers and the contexts of the frame are
      // ours to release now: the detach of the frame that comes later finds the frame not live any more.
      this._releaseFrame(id, {tellClient: false});
    }
  }

  // What the handler keeps for a frame that ended: its workers end (the process that held them may be gone, or
  // may never say so), then its contexts go. `tellClient`: the client knows the frame, so it is told of each
  // context; a frame it dropped itself (a commit above it) took them along.
  _releaseFrame(frameId, {tellClient}) {
    for (const [workerId, worker] of [...this._workers]) {
      if (worker._frameId === frameId)
        this._onWorkerDestroyed({workerId});
    }
    const contexts = this._contextsOfFrame.get(frameId);
    if (contexts) {
      for (const contextId of contexts) {
        this._contextFrame.delete(contextId);
        if (tellClient)
          this._session.emitEvent('Runtime.executionContextDestroyed', {executionContextId: contextId});
      }
      this._contextsOfFrame.delete(frameId);
    }
  }

  // The frames the parent knows below a document restored from the cache come back with it, in every process: each is
  // announced and committed again with the document it had (the client dropped the frames below the frame at the commit
  // of the restore, with their addresses), parents first. The content process says the ones it holds as well; the
  // announcement is told once.
  _reannounceAfterRestore(frameId) {
    for (const below of this._frameLifecycle.framesBelow(frameId)) {
      this._onFrameAttached(below);
      const document = this._frameNavigations.lastDocument(below.frameId);
      if (document) {
        this._emitFrameKeyed('Page.navigationCommitted',
            {frameId: below.frameId, navigationId: document.navigationId, url: document.url,
             name: this._nameFromTheEmbedder(below.frameId) || document.name}, below.frameId);
      }
    }
  }

  // A frame attaches, as the parent sees it (FrameLifecycle) or as the process that holds it says (the page agent: an
  // iframe starts in the process of its embedder and may leave it for a process of its own). While its parent frame has a
  // navigation in flight it is not told: the client drops
  // the frames below a frame when a document commits in it, and would drop this one at once. The commit says it
  // (_onNavigationCommitted).
  _onFrameSeenByTheParent(frame) {
    const parent = frame.parentFrameId;
    // The parent's navigation is in flight, or the parent itself is held back.
    if (parent !== undefined &&
        (this._frameNavigations.pendingNavigationId(parent) !== undefined || this._heldBackFrames.has(parent))) {
      this._heldBackFrames.set(frame.frameId, frame);
      return;
    }
    this._onFrameAttached(frame);
  }

  // The frames held back that are below `frameId`, parents first (they were held in the order they attached). Each is
  // seen again as its own parent is now: a frame whose parent still navigates, waits for its name or is held back itself
  // stays held, because the commit of that parent would drop it from the client, and nothing would say it again.
  _announceHeldBackFramesBelow(frameId) {
    for (const [id, held] of [...this._heldBackFrames]) {
      if (!this._isBelow(held.parentFrameId, frameId))
        continue;
      this._heldBackFrames.delete(id);
      this._onFrameSeenByTheParent(held);
    }
  }

  _isBelow(parentFrameId, ancestorFrameId) {
    for (let parent = parentFrameId; parent !== undefined; ) {
      if (parent === ancestorFrameId)
        return true;
      const held = this._heldBackFrames.get(parent);
      parent = held ? held.parentFrameId : this._parentOfFrame.get(parent);
    }
    return false;
  }

  _onFrameAttached({frameId, parentFrameId}) {
    if (this._liveFrameIds.has(frameId))
      return;
    this._liveFrameIds.add(frameId);
    this._parentOfFrame.set(frameId, parentFrameId);
    this._session.emitEvent('Page.frameAttached', {frameId, parentFrameId});
    this._reportedFrameIds.add(frameId);
    const events = this._frameEventsBeforeFrame.get(frameId) || [];
    this._frameEventsBeforeFrame.delete(frameId);
    for (const {protocolEventName, payload} of events)
      this._leaveForTheClient(protocolEventName, payload);
    if (!this._restoreBeingSaid)
      this._tellWorkersNotToldYet();
  }

  _onFrameDetached(frameId) {
    // Requests held for the commit of a frame that ends are told before it does.
    this._releaseHeldRequests(frameId);
    // A frame takes the frames below it along: the client drops the subtree at the detach of the frame, so each frame
    // below that it knows is told first, the deepest first (the order of a crash), and the ones held back are
    // never announced. The detach the engine says of each of them later finds them gone: said once.
    this._detachFramesBelow(frameId);
    this._heldBackFrames.delete(frameId);
    this._payReady(frameId);
    // A frame the handler does not hold live (the client dropped it at a commit above it, or never heard of it)
    // still leaves nothing behind; only a frame the client knows is told of its end.
    const live = this._liveFrameIds.delete(frameId);
    this._parentOfFrame.delete(frameId);
    this._frameNavigations.forget(frameId);
    this._releaseRepliesOfFrame(frameId);
    this._toldDocuments().delete(frameId);
    // The workers of the frame end with it, then its contexts, then the frame: the order the content process kept
    // when it was the only voice. If the process says it later, what it says finds nothing to end.
    this._releaseFrame(frameId, {tellClient: live});
    if (live) {
      // The queue behind the `load` of this frame goes with it, but a request the client heard of must not stay open for
      // ever: the network ends held in that queue (and the responses held with them) leave before the frame does.
      this._tellNetworkEndsHeldBehindLoad(frameId);
      this._session.emitEvent('Page.frameDetached', {frameId});
    }
    // A frame whose own `load` waited for a barrier goes with its queue: the answer, when it comes, finds nothing.
    this._barrierQueues().delete(frameId);
  }

  // What the queue behind the `load` of a frame that detaches holds of the network: each `Network.requestFinished` and
  // `Network.requestFailed`, in order, and the `Network.responseReceived` of those requests when it is held too, but only
  // for a request whose start the client was told. A request whose `Network.requestWillBeSent` is held in the same queue was
  // never heard of: it is dropped whole, so no end goes out without its start. The rest of the queue is dropped with the
  // frame, as it always was.
  _tellNetworkEndsHeldBehindLoad(frameId) {
    const queue = this._barrierQueues().get(frameId);
    if (!queue)
      return;
    const isEnd = name => name === 'Network.requestFinished' || name === 'Network.requestFailed';
    const startHeld = new Set();
    for (const [protocolEventName, payload] of queue) {
      if (protocolEventName === 'Network.requestWillBeSent')
        startHeld.add(payload.requestId);
    }
    const ended = new Set();
    for (const [protocolEventName, payload] of queue) {
      if (isEnd(protocolEventName) && !startHeld.has(payload.requestId))
        ended.add(payload.requestId);
    }
    for (const [protocolEventName, payload] of queue) {
      if ((isEnd(protocolEventName) || protocolEventName === 'Network.responseReceived') && ended.has(payload.requestId))
        this._leaveForTheClient(protocolEventName, payload);
    }
  }

  // The frames below `frameId`, as the handler holds them (announced or held back), ended with it.
  _detachFramesBelow(frameId) {
    const parentOf = id => this._parentOfFrame.get(id) ?? this._heldBackFrames.get(id)?.parentFrameId;
    const depthOf = id => {
      let depth = 0;
      for (let p = parentOf(id); p !== undefined; p = parentOf(p))
        depth++;
      return depth;
    };
    const below = [];
    for (const id of [...this._liveFrameIds, ...this._heldBackFrames.keys()]) {
      if (id !== frameId && this._isBelow(parentOf(id), frameId))
        below.push(id);
    }
    below.sort((a, b) => depthOf(b) - depthOf(a));
    for (const id of below) {
      if (this._heldBackFrames.has(id)) {
        this._heldBackFrames.delete(id);
        continue;
      }
      this._onFrameDetached(id);
    }
  }

  async ['Page.close']({runBeforeUnload}) {
    // Postpone target close to deliver response in session.
    Services.tm.dispatchToMainThread(() => {
      this._pageTarget.close(runBeforeUnload);
    });
  }

  async ['Page.setViewportSize']({viewportSize}) {
    await this._pageTarget.setViewportSize(viewportSize === null ? undefined : viewportSize);
  }
  async ['Runtime.evaluate'](options) {
    return await this._afterTheCommitsBelow(options.executionContextId, this._contentPage.send('evaluate', options));
  }

  async ['Runtime.callFunction'](options) {
    return await this._afterTheCommitsBelow(options.executionContextId, this._contentPage.send('callFunction', options));
  }

  async ['Runtime.getObjectProperties'](options) {
    return await this._contentPage.send('getObjectProperties', options);
  }

  async ['Runtime.disposeObject'](options) {
    return await this._contentPage.send('disposeObject', options);
  }

  // page.requestGC(): the collection Playwright asks for, then the release about:memory's "Minimize memory usage" does
  // (nsIMemoryReporterManager.minimizeMemoryUsage: three rounds of the `memory-pressure` / `heap-minimize` notification, which
  // the content processes are told too, then the allocator gives its freed pages back). The command answers when the release
  // is done. It is the whole browser's, not one page's: the pages kept for Back and Forward and the processes started ahead of
  // need go with it, as they do in a Firefox short of memory.
  async ['Heap.collectGarbage']() {
    Services.obs.notifyObservers(null, "child-gc-request");
    Cu.forceGC();
    Services.obs.notifyObservers(null, "child-cc-request");
    Cu.forceCC();
    await new Promise(released => {
      Cc["@mozilla.org/memory-reporter-manager;1"].getService(Ci.nsIMemoryReporterManager).minimizeMemoryUsage(released);
    });
  }

  async ['Network.setExtraHTTPHeaders']({headers}) {
    this._pageNetwork.setExtraHTTPHeaders(headers);
  }

  async ['Network.setRequestInterception']({enabled}) {
    if (enabled)
      this._pageNetwork.enableRequestInterception();
    else
      this._pageNetwork.disableRequestInterception();
  }

  async ['Network.resumeInterceptedRequest']({requestId, url, method, headers, postData}) {
    this._pageNetwork.resumeInterceptedRequest(requestId, url, method, headers, postData);
  }

  async ['Network.abortInterceptedRequest']({requestId, errorCode}) {
    this._pageNetwork.abortInterceptedRequest(requestId, errorCode);
  }

  async ['Network.fulfillInterceptedRequest']({requestId, status, statusText, headers, base64body}) {
    this._pageNetwork.fulfillInterceptedRequest(requestId, status, statusText, headers, base64body);
  }

  // Stealthfox 2026-08-30: put back together with the command in the protocol.
  async ['Network.getResponseBody']({requestId}) {
    return this._pageNetwork.getResponseBody(requestId);
  }


  async ['Page.setFileInputFiles'](options) {
    return await this._contentPage.send('setFileInputFiles', options);
  }

  async ['Page.setUserInput'](options) {
    return await this._contentPage.send('setUserInput', options);
  }

  async ['Page.selectOptions'](options) {
    return await this._contentPage.send('selectOptions', options);
  }

  async ['Page.setEmulatedMedia']({colorScheme, type, reducedMotion, forcedColors, contrast}) {
    // Stealthfox: reduced motion, forced colors and contrast are NOT imposed
    // from here any more. Their declarations live in invisible_core as prefs,
    // and the BrowsingContext override short-circuited them: Gecko looks at the
    // override first and only reads LookAndFeel when that one is None.
    //
    // It REFUSES rather than ignoring silently. Ignoring would make this API a
    // lie: the caller believes it changed a media feature and the page answers
    // something else. A refusal names the real knob.
    const imposed = Object.entries({reducedMotion, forcedColors, contrast})
        .filter(entry => entry[1] !== undefined && entry[1] !== null && entry[1] !== '')
        .map(entry => entry[0]);
    if (imposed.length)
      throw new Error('Page.setEmulatedMedia: ' + imposed.join(', ') + ' cannot be set from here; invisible_core declares them in the profile');
    this._pageTarget.setColorScheme(colorScheme || null);
    this._pageTarget.setEmulatedMedia(type);
  }

  async ['Page.bringToFront'](options) {
    await this._pageTarget.activateAndRun(() => {});
  }

  async ['Page.setCacheDisabled']({cacheDisabled}) {
    return await this._pageTarget.setCacheDisabled(cacheDisabled);
  }
  async ['Page.getContentSecurityPolicy'](options) {
    return await this._contentPage.send('getContentSecurityPolicy', options);
  }
  async ['Page.adoptNode'](options) {
    return await this._contentPage.send('adoptNode', options);
  }

  async ['Page.screenshot']({ mimeType, clip, omitDeviceScaleFactor, quality = 80}) {
    const rect = new DOMRect(clip.x, clip.y, clip.width, clip.height);

    let browsingContext = this._pageTarget.linkedBrowser().browsingContext;
    // `win.devicePixelRatio` returns a non-overriden value to priveleged code.
    // See https://bugzilla.mozilla.org/show_bug.cgi?id=1761032
    // See https://phabricator.services.mozilla.com/D141323
    const devicePixelRatio = browsingContext.overrideDPPX || this._pageTarget._window.devicePixelRatio;
    const scale = omitDeviceScaleFactor ? 1 : devicePixelRatio;
    const canvasWidth = rect.width * scale;
    const canvasHeight = rect.height * scale;

    const MAX_CANVAS_DIMENSIONS = 32767;
    const MAX_CANVAS_AREA = 472907776;
    if (canvasWidth > MAX_CANVAS_DIMENSIONS || canvasHeight > MAX_CANVAS_DIMENSIONS)
      throw new Error('Cannot take screenshot larger than ' + MAX_CANVAS_DIMENSIONS);
    if (canvasWidth * canvasHeight > MAX_CANVAS_AREA)
      throw new Error('Cannot take screenshot with more than ' + MAX_CANVAS_AREA + ' pixels');

    let snapshot;
    // Every error is tried again, as it always was, but not for ever: the real one is thrown when the time is up.
    const deadline = Date.now() + SNAPSHOT_RETRY_MS;
    while (!snapshot) {
      // Read at each attempt: the top changes with a navigation to another group, and the one read before the
      // first attempt would be the page that went.
      browsingContext = this._pageTarget.linkedBrowser().browsingContext;
      try {
        snapshot = await browsingContext.currentWindowGlobal.drawSnapshot(
          rect,
          scale,
          "rgb(255,255,255)"
        );
      } catch (e) {
        // The currentWindowGlobal.drawSnapshot might throw
        // NS_ERROR_LOSS_OF_SIGNIFICANT_DATA if called during navigation.
        // wait a little and re-try.
        if (Date.now() > deadline)
          throw e;
        await new Promise(x => setTimeout(x, 50));
      }
    }

    const win = browsingContext.topChromeWindow;
    const canvas = win.document.createElementNS('http://www.w3.org/1999/xhtml', 'canvas');
    // The canvas lives in the chrome document of the page's window, in the parent
    // process, and keeps its backing store until the garbage collector reaches it.
    // It is emptied here on every way out, and the snapshot is closed on every way
    // out too, also when drawImage or the encoder throws.
    try {
      canvas.width = canvasWidth;
      canvas.height = canvasHeight;
      let ctx = canvas.getContext('2d');
      try {
        ctx.drawImage(snapshot, 0, 0);
      } finally {
        snapshot.close();
      }

      if (mimeType === 'image/jpeg') {
        if (quality < 0 || quality > 100)
          throw new Error('Quality must be an integer value between 0 and 100; received ' + quality);
        quality /= 100;
      } else {
        quality = undefined;
      }
      const dataURL = canvas.toDataURL(mimeType, quality);
      return { data: dataURL.substring(dataURL.indexOf(',') + 1) };
    } finally {
      snapshot.close();
      canvas.width = 0;
      canvas.height = 0;
    }
  }

  // The quads of a node in the CSS pixels of the main document, the viewport of the top as origin. The node
  // is measured where it lives (up to the fragment root of its process: one layout call, as the page has
  // always been measured), then carried up one process boundary at a time by the box of the <iframe> that
  // holds its root, measured in the embedder's process.
  async ['Page.getContentQuads']({frameId, objectId}) {
    const mux = this._contentChannel;
    let {quads, rootFrameId, viewport} = await this._contentPage.send('getFrameQuads', {frameId, objectId});
    while (this._rootIdOf(rootFrameId) !== mux.mainRootId()) {
      const transform = await this._contentPage.send('frameBoxTransform', {childFrameId: rootFrameId});
      if (transform.empty)
        return {quads: []};
      if (transform.parentRootFrameId === rootFrameId)
        throw new Error('Frame ' + rootFrameId + ' is its own parent');
      quads = quads.map(quad => mapQuad(transform, viewport, quad));
      rootFrameId = transform.parentRootFrameId;
      if (this._rootIdOf(rootFrameId) !== mux.mainRootId())
        viewport = await this._contentPage.send('frameViewport', {frameId: rootFrameId});
    }
    return {quads};
  }

  // Where the viewport of a frame starts, in the CSS pixels of the main document (the viewport of the top as
  // origin, scroll applied: what getBoundingClientRect of the top would say of a box that starts there). The
  // origin of the frame's viewport is carried up one <iframe> at a time, by the content box of the <iframe>
  // measured where the <iframe> is, the way Page.getContentQuads carries a node: a step inside one process
  // and a step across a process boundary are the same call. The client turns a point of the main document into
  // the point of the frame by taking this from it; window.mozInnerScreenX/Y of the frame cannot say it, they
  // are the same in every process of the window.
  async ['Page.getFrameOrigin']({frameId}) {
    const mux = this._contentChannel;
    let point = {x: 0, y: 0};
    // Where one CSS pixel along the frame's x and along its y goes in the main document: the images of
    // (1,0) and (0,1). A box that is not a translation (a CSS scale, a skew, a rotation on the <iframe> or on
    // something above it) makes them different from (1,0) and (0,1); the client needs them to take a point of
    // the main document back to the frame.
    let ex = {x: 1, y: 0};
    let ey = {x: 0, y: 1};
    let current = frameId;
    while (this._rootIdOf(current) !== mux.mainRootId() || this._rootFrameIdOf(current) !== current) {
      const viewport = await this._contentPage.send('frameViewport', {frameId: current});
      const transform = await this._contentPage.send('frameBoxTransform', {childFrameId: current});
      if (transform.empty)
        throw new Error('Frame ' + current + ' has no box');
      if (transform.parentRootFrameId === current)
        throw new Error('Frame ' + current + ' is its own parent');
      point = mapPoint(transform, viewport, point);
      // The linear part of this step: u = x / width, v = y / height, so (1,0) goes to Ex / width, (0,1) to Ey / height.
      const lx = {x: transform.Ex.x / viewport.width, y: transform.Ex.y / viewport.width};
      const ly = {x: transform.Ey.x / viewport.height, y: transform.Ey.y / viewport.height};
      const apply = v => ({x: v.x * lx.x + v.y * ly.x, y: v.x * lx.y + v.y * ly.y});
      ex = apply(ex);
      ey = apply(ey);
      current = transform.parentRootFrameId;
    }
    return {x: point.x, y: point.y, ex, ey};
  }

  // The root (the id of its browsing context) a frame belongs to. The mux does not know it for a frame in
  // navigation: the command is tried again by the caller.
  _rootIdOf(frameId) {
    const rootId = this._contentChannel.rootOf(frameId);
    if (rootId === null)
      throw new Error('root of frame ' + frameId + ' unknown, retry');
    return rootId;
  }

  // The frame id of the root a frame belongs to.
  _rootFrameIdOf(frameId) {
    const rootId = this._rootIdOf(frameId);
    let browsingContext = this._pageTarget.frameIdToBrowsingContext(frameId);
    while (browsingContext.id !== rootId)
      browsingContext = browsingContext.parent;
    return helper.browsingContextToFrameId(browsingContext);
  }

  // A load of the client is answered after the client was told the end of every navigation of the frame that was still to
  // be told when the load started: the client reads a commit that comes after the answer as the end of its own load. The
  // load itself does not wait: a document that has its start and not its end does not commit until its server says the
  // rest, and the load is what cuts it. So the end of a navigation that was not in flight before the load, its own
  // included, releases the answer at once, and so does the detach of the frame. With nothing to be told, no wait.
  // A commit restored from the back-forward cache has an id of its own ('nav-bfcache-N') and releases like any other.
  // Limit of goBack, goForward and reload: the client reads their end from the first navigation that starts after its
  // command, not from the answer, so a commit of an older navigation that arrives late can still be read as theirs.
  async _replyAfterEnds(frameId, load) {
    const before = this._frameNavigations.toBeEnded(frameId);
    if (!before.size)
      return load();
    // Held before the load: an end it tells inside its own call is not missed.
    const held = { frameId, before, left: new Set(before) };
    const released = new Promise(release => held.release = release);
    this._repliesHeld.add(held);
    try {
      await load();
    } catch (error) {
      this._repliesHeld.delete(held);
      throw error;
    }
    await released;
  }

  _releaseReplies(frameId, navigationId) {
    if (!navigationId)
      return;
    for (const held of this._repliesHeld) {
      if (held.frameId !== frameId)
        continue;
      if (held.before.has(navigationId)) {
        held.left.delete(navigationId);
        if (held.left.size)
          continue;
      }
      this._repliesHeld.delete(held);
      held.release();
    }
  }

  // A frame that ends says no end of its navigations.
  _releaseRepliesOfFrame(frameId) {
    for (const held of this._repliesHeld) {
      if (held.frameId !== frameId)
        continue;
      this._repliesHeld.delete(held);
      held.release();
    }
  }

  _topFrameId() {
    const top = this._pageTarget.linkedBrowser()?.browsingContext;
    return top && helper.browsingContextToFrameId(top);
  }

  // A navigation that is not the page's to lose: one of the client, or one handed to the download handler.
  _leaveNavigation(navigationId) {
    if (!navigationId)
      return;
    const left = this._navigationsToLeave || (this._navigationsToLeave = new Set());
    left.add(navigationId);
    if (left.size > 16)
      left.delete(left.values().next().value);
  }

  // The page's own navigation in flight is stopped before ours is loaded. Left alone, the parent cancels it only when
  // the content process gets our load; answered before that, it changes the process of the tab under our load, which
  // dies (NS_BINDING_ABORTED, DocumentLoadListener::MaybeTriggerProcessSwitch). Not when a document of the page listens
  // to beforeunload: the content process asks it inside our load, after this stop, and a page that says no must keep
  // its navigation. For those the race stays.
  _stopThePagesNavigation(frameId, browsingContext) {
    const pending = this._frameNavigations.pendingNavigationId(frameId);
    if (pending === undefined || this._navigationsToLeave?.has(pending))
      return;
    if (browsingContext.getAllBrowsingContextsInSubtree().some(context => context.currentWindowGlobal?.hasBeforeUnload))
      return;
    browsingContext.stop(Ci.nsIWebNavigation.STOP_NETWORK);
  }

  async ['Page.navigate']({frameId, url, referer}) {
    let browsingContext = this._pageTarget.frameIdToBrowsingContext(frameId);
    // A load of the top waits for the change of process in flight, then goes to the context that replaced it.
    const change = !browsingContext.parent && this._pageTarget.switchGate?.pending();
    if (change) {
      await change;
      browsingContext = this._pageTarget.frameIdToBrowsingContext(frameId);
    }
    let sameDocumentNavigation = false;
    let _uri;
    try {
      _uri = NetUtil.newURI(url);
    } catch (e) {
      throw new Error(`Invalid url: "${url}"`);
    }
    try {
      // This is the same check that verifies browser-side if this is the same-document navigation.
      // See CanonicalBrowsingContext::SupportsLoadingInParent.
      // equalsExceptRef can throw if currentURI is a special/incompatible type (e.g. during
      // proxy auth error or initial page load) - treat as cross-document navigation in that case.
      sameDocumentNavigation = browsingContext.currentURI && _uri.hasRef && _uri.equalsExceptRef(browsingContext.currentURI);
    } catch (e) {
      sameDocumentNavigation = false;
    }
    let referrerURI = null;
    let referrerInfo = null;
    if (referer) {
      try {
        referrerURI = NetUtil.newURI(referer);
        const ReferrerInfo = Components.Constructor(
          '@mozilla.org/referrer-info;1',
          'nsIReferrerInfo',
          'init'
        );
        referrerInfo = new ReferrerInfo(Ci.nsIReferrerInfo.UNSAFE_URL, true, referrerURI);
      } catch (e) {
        throw new Error(`Invalid referer: "${referer}"`);
      }
    }

    if (!sameDocumentNavigation)
      this._clientNavigates = frameId;
    let navigationId;
    const load = () => {
      if (!sameDocumentNavigation && !browsingContext.parent)
        this._stopThePagesNavigation(frameId, browsingContext);
      const unsubscribe = helper.addObserver((started, topic, loadIdentifier) => {
        // Only the load of the context being navigated: another frame may begin one while this call runs.
        if (started.id !== browsingContext.id)
          return;
        navigationId = helper.toProtocolNavigationId(loadIdentifier);
      }, 'juggler-navigation-started-browser');
      browsingContext.loadURI(Services.io.newURI(url), {
        triggeringPrincipal: Services.scriptSecurityManager.getSystemPrincipal(),
        loadFlags: Ci.nsIWebNavigation.LOAD_FLAGS_IS_LINK,
        referrerInfo,
        // postData: null,
        // headers: null,
        // Fake user activation.
        hasValidUserGestureActivation: true,
      });
      unsubscribe();
      this._leaveNavigation(navigationId);
    };
    if (sameDocumentNavigation)
      load();
    else
      await this._replyAfterEnds(frameId, load);

    return {
      navigationId: sameDocumentNavigation ? null : navigationId,
    };
  }

  async ['Page.goBack']({}) {
    const change = this._pageTarget.switchGate?.pending();
    if (change)
      await change;
    const browsingContext = this._pageTarget.linkedBrowser().browsingContext;
    // goBack() below traverses to index - 1 like history.back(), so the guard
    // must ask the same question. canGoBack is the back BUTTON's rule: with
    // browser.navigation.requireUserInteraction it skips entries nobody
    // interacted with, and refused a go_back over an entry the page left by
    // script (or one whose interaction mark was lost under load). Marionette's
    // WebDriver Back uses the same getter.
    if (!browsingContext.embedderElement?.canGoBackIgnoringUserInteraction)
      return { success: false };
    this._clientNavigates = '*';
    await this._replyAfterEnds(this._topFrameId(), () => browsingContext.goBack());
    return { success: true };
  }

  async ['Page.goForward']({}) {
    const change = this._pageTarget.switchGate?.pending();
    if (change)
      await change;
    const browsingContext = this._pageTarget.linkedBrowser().browsingContext;
    if (!browsingContext.embedderElement?.canGoForward)
      return { success: false };
    this._clientNavigates = '*';
    await this._replyAfterEnds(this._topFrameId(), () => browsingContext.goForward());
    return { success: true };
  }

  async ['Page.reload']() {
    const change = this._pageTarget.switchGate?.pending();
    if (change)
      await change;
    this._clientNavigates = '*';
    await this._replyAfterEnds(this._topFrameId(), () => this._pageTarget.activateAndRun(() => {
      const doc = this._pageTarget._tab.linkedBrowser.ownerDocument;
      doc.getElementById('Browser:Reload').doCommand();
    }));
  }

  async ['Page.elementAtom'](options) {
    return await this._contentPage.send('elementAtom', options);
  }

  // The title as Marionette reads it, in the parent: the top document's
  // window global, so a page busy in a script does not hold the answer.
  ['Page.title']() {
    const browsingContext = this._pageTarget.linkedBrowser().browsingContext;
    return {title: browsingContext?.currentWindowGlobal?.documentTitle ?? ''};
  }

  async ['Page.describeNode'](options) {
    const result = await this._contentPage.send('describeNode', options);
    // The client turns contentFrameId into a Frame it already holds: a frame it was not told of yet
    // (the parent announces it, FrameLifecycle) or has been told is gone is not named, so the answer is
    // not one it cannot place. _liveFrameIds: announced and not detached.
    if (result.contentFrameId && !this._liveFrameIds.has(result.contentFrameId))
      result.contentFrameId = undefined;
    return result;
  }

  async ['Page.scrollIntoViewIfNeeded'](options) {
    const result = await this._contentPage.send('scrollIntoViewIfNeeded', options);
    // A node in a frame of another process scrolls its own frame here; Gecko sends the scroll of the frame's
    // <iframe> to its embedder as a message of its own, which the embedder applies as it arrives. The client
    // reads the quads of the node as soon as this answers, so the answer waits for the embedders: one
    // request to each, from the node's root up. The scroll message left the node's process before this
    // command's answer did, and reaches the embedder before the request does on the same channel.
    let rootFrameId = this._rootFrameIdOf(options.frameId);
    while (this._rootIdOf(rootFrameId) !== this._contentChannel.mainRootId()) {
      const transform = await this._contentPage.send('frameBoxTransform', {childFrameId: rootFrameId});
      rootFrameId = transform.parentRootFrameId;
    }
    return result;
  }

  async ['Page.setInitScripts']({ scripts }) {
    return await this._pageTarget.setInitScripts(scripts);
  }

  async ['Page.addBinding']({ worldName, name, script }) {
    return await this._pageTarget.addBinding(worldName, name, script);
  }

  // THE KEYBOARD AND THE MOUSE TOOK DIFFERENT ROADS, AND THE PAGE COULD SEE
  // THE DIFFERENCE.
  //
  // `dispatchMouseEvent`, `dispatchWheelEvent`, `reload` and `bringToFront` all
  // go through `activateAndRun()`, which calls `window.focus()` and selects the
  // tab BEFORE acting - the upstream comment on the mouse path says why ("We
  // must switch to proper tab..."). The keyboard path did not: it went straight
  // to the content process, so keys reached a page that did NOT have focus. A
  // human cannot do that: typing into a window means bringing it forward first,
  // which is exactly what our mouse already did.
  //
  // Measured 2026-08-23 on the product, reading `document.hasFocus()` INSIDE the
  // keydown handler - five cases, and only the last one was healthy:
  //   1) one page, typing                       -> true   (the common, healthy case)
  //   2) two pages, typing into the front one    -> true
  //   3) two pages, typing into the BACK one     -> FALSE  <- the tell
  //   4) same back page, but with the MOUSE      -> true   (activateAndRun)
  //   5) keyboard right after that click         -> true   (the click had activated it)
  // So the defect is not "focus is missing", it is the ASYMMETRY: the same page
  // at the same instant answers true to the mouse and false to the keyboard, and
  // one `document.hasFocus()` inside a keydown is enough to see it.
  //
  // The remedy is at the origin and is not a patch: focus is not faked and
  // `hasFocus` is not corrected, the keyboard's input is routed through the SAME
  // activation the mouse already uses. When the tab is already the selected one,
  // `activateAndRun` only calls `window.focus()` on an already focused window,
  // which emits nothing and costs nothing.
  //
  // It holds for all direct input - keys, inserted text, touch - not only for
  // the measured case: the defect belongs to the class, and fixing one member
  // would leave the others to diverge on their own (rule 16).
  async ['Page.dispatchKeyEvent']({type, keyCode, code, key, repeat, location, text, latency, stroke, at}) {
    // key events don't fire if we are dragging.
    if (this._isDragging) {
      if (type === 'keydown' && key === 'Escape') {
        // The platform's drag loop ends a cancelled drag with the exit of the drop target and the end of the
        // session, marked as the user's: that is the door's `dragcancel`. The parent session may not exist yet
        // (the content process has started the drag and the parent has not begun its own): then the release that
        // follows ends the content's, as Mozilla does when the parent's gesture stops
        // (EventStateManager::StopTrackingDragGesture).
        const session = this._parentDragSession();
        if (session) {
          const page = await this._pagePixels();
          const point = page.inBrowser(this._lastMousePosition.x, this._lastMousePosition.y);
          this._sendDragEvent(this._pageTarget._window, 'dragcancel', page.browser, point.x, point.y, 0, this._dragButtons);
        }
        // Escape ends the gesture as surely as the release does, and the
        // watcher goes with it: it still holds the `dragstart` that started
        // this drag, so without this the next `mousemove` would adopt the very
        // session Escape just cancelled.
        this._endGesture();
      }
      return;
    }
    // [B299] After the mouse and the wheel of the page that wait, and, for an event of a stroke, at its instant. The
    // instant says who receives a release: the command's own turn comes after the handler of the keydown, when a popup
    // it opened is already in front. The birth of the key is decided here too, right before it is sent (_keyBirth).
    const ticket = await this._passInputGate({stroke, at, latency});
    const instant = ticket.born();
    // Inside activateAndRun: the window is focused and the tab chosen, so the focused context is read after the
    // activation. The root is decided once, before the key's own latency, as the key is already on its way to the
    // frame that had the focus when it was sent.
    // A release brings nothing to the front.
    const release = type === 'keyup';
    return await this._pageTarget.activateAndRun(async (broughtForward, cameForward) => {
      // The release stays behind only when another page of the client really is in front: with none there (a window
      // just born, no active window for a moment) this page gets its keyup as ever.
      // Who had the front at the instant of the release; with no instant, or before every turn known, who has it now.
      const then = release && instant != null ? this._pageTarget.pageInFrontAt(instant) : undefined;
      const front = !release || broughtForward ? null
          : then !== undefined ? (then === this._pageTarget ? null : then)
          : this._pageTarget.isInFront() ? null : this._pageTarget.pageInFront();
      if (front)
        return this._releaseBehind(front, code, {type, keyCode, code, key, repeat, location, text}, ticket, latency);
      const root = await this._rootForInput(cameForward);
      const born = this._keyBirth(this._pageTarget, ticket, latency);
      return this._contentChannel.sendTo(root, 'page', 'dispatchKeyEvent',
          this._heldKey(code, root, {type, keyCode, code, key, repeat, location, text, born}));
    }, {goesOn: release});
  }

  // Stealthfox [F418]: the birth of a key or of an inserted text, decided here as that of a mouse event. The door of the
  // window of `pageTarget` takes the instant (the plan's for an event of a stroke, `latency` before now for any other),
  // joins it to the order of the births of that window, where the mouse's and the wheel's are, and gives back the ticks
  // the content process stamps (0: none). Ask right before the command is sent, so the order of the births is that of
  // the deliveries.
  _keyBirth(pageTarget, ticket, latency) {
    return pageTarget._window.windowUtils.jugglerKeyBirth(ticket.birthToDeclare(latency));
  }

  /** The root a key went down in is where its release goes when the page is no longer in front. */
  _heldKey(code, root, event) {
    if (event.type !== 'keyup')
      this._keyRoots.set(code, root);
    return event;
  }

  // The key is let go while the page is no longer in front (its keydown put a popup there). The platform gives a
  // release to what is in front at that moment: the page in front gets the keyup, with no keydown before it (retail
  // Firefox on Windows: the popup of window.open gets it once it has the focus). The process that took the keydown
  // lets the key go with no event.
  async _releaseBehind(front, code, event, ticket, latency) {
    // The page that took the keydown may have closed: there is then no key to let go there.
    try {
      await this._contentChannel.sendTo(this._keyRoots.get(code) ?? this._focusedRootId(), 'page', 'dispatchKeyEvent',
          {...event, behind: true});
    } catch (e) {
      tracePageHandler('page-handler', 'the page of the keydown took no release', {error: String(e)});
    }
    const {type, keyCode, key, repeat, location} = event;
    // A page that is being born or is closing receives nothing, and the release has not failed.
    try {
      const channel = front.channel();
      const root = this._focusedRootId(front, channel);
      // The key belongs to the window of the page in front, and is born in its order.
      const born = this._keyBirth(front, ticket, latency);
      await channel.sendTo(root, 'page', 'dispatchKeyEvent', {type, keyCode, code, key, repeat, location, born});
    } catch (e) {
      tracePageHandler('page-handler', 'the page in front took no release', {error: String(e)});
    }
  }

  /**
   * The root that receives the input of a command. Right after the command has brought the page in front, the parent
   * knows only the top of its window: the focus of a frame of another process comes back a round trip later, and a key
   * sent meanwhile went to the document of the top. So the processes are asked, from the top down, where the focus is,
   * and the one that has it answers when its document has the focus. No time is waited.
   */
  async _rootForInput(cameForward) {
    const root = cameForward ? await this._settledFocusRoot() : null;
    return root ?? this._focusedRootId();
  }

  /**
   * Null when there is nothing to wait for, or no answer can come: the parent's own view then decides. The bound of the
   * activation closes the race too: this runs in the one activation chain of every window, so a question that is never
   * answered (a request the channel keeps for an actor that never comes, a hung process, a document that never gets the
   * focus) would stop the commands of all of them.
   */
  async _settledFocusRoot() {
    const page = this._pageTarget;
    const channel = this._contentChannel;
    const window = page._window;
    const browser = page.linkedBrowser();
    // A turn of the parent: after "activate" the window still gives the focus back to what had it.
    await new Promise(resolve => Services.tm.dispatchToMainThread(resolve));
    // Not in front, the focus in the browser's own chrome, or behind a dialog: no document of the page gets the focus.
    if (Services.focus.activeWindow !== window || browser.ownerDocument.activeElement !== browser || page.dialogs().length)
      return null;
    let lose;
    const lost = new Promise(resolve => { lose = () => resolve(null); });
    const stops = [
      helper.addEventListener(window, 'deactivate', lose),
      helper.addEventListener(window, 'unload', lose),
      helper.on(page, PageTarget.Events.DialogOpened, lose),
    ];
    let timer;
    const expired = new Promise(resolve => {
      timer = setTimeout(() => {
        dump(`juggler: no document said it has the focus within ${PageTarget.ACTIVATION_WAIT_MS} ms: the key goes by what the parent sees\n`);
        resolve(null);
      }, PageTarget.ACTIVATION_WAIT_MS);
    });
    const walk = async () => {
      let rootId = channel.mainRootId();
      // A process that goes away or changes document rejects or answers `lost`: the wait ends there.
      for (;;) {
        const answer = await channel.sendTo(rootId, 'page', 'focusHere', {});
        if (!answer || answer.lost)
          return null;
        if (!answer.remote)
          return rootId;
        const context = helper.collectAllBrowsingContexts(browser.browsingContext).find(bc => bc.id === answer.remote);
        rootId = context ? channel.frameRootOf(context) : null;
        if (rootId === null)
          return null;
      }
    };
    try {
      return await Promise.race([walk().catch(() => null), lost, expired]);
    } finally {
      clearTimeout(timer);
      for (const stop of stops)
        stop();
    }
  }

  /**
   * The root of the fragment that holds the focused browsing context of THIS page: the process that has to
   * receive the key, because the text input processor of a process delivers to its own documents only. The
   * main root when the focus is not in this page's content: in the browser's chrome, in another tab or window
   * (`focusedContentBrowsingContext` is the browser's, not the page's), or in a root not known yet (a context
   * moving between processes has no document to receive the key).
   *
   * The context is read at every key and not kept: an iframe that changes process with the focus in it keeps
   * its context and gets a new root.
   */
  _focusedRootId(page = this._pageTarget, channel = this._contentChannel) {
    const main = channel.mainRootId();
    const focused = Services.focus.focusedContentBrowsingContext;
    if (!focused || focused.top !== page.linkedBrowser().browsingContext)
      return main;
    return channel.frameRootOf(focused) ?? main;
  }

  /**
   * A root's content went: `{rootId, isMain}`. The gesture ends with the main root's: a drag begun there has no
   * page left to receive it, and the parent session, which does not depend on content speaking, ends with it. The
   * end of a frame's process leaves the page's gesture where it is.
   *
   * It is `PageTarget.removeActor` that signals it, because that is the one measured to still arrive: it runs in
   * the parent. `pageNavigationCommitted` and `pageReady` were tried first and do not arrive in that case - they
   * come from content, which has stopped. [B216]
   *
   * AND IT ENDS ONLY THE GESTURE. An earlier version also disposed every pending event watcher here, on every
   * actor swap - which is every navigation - and that broke input delivery: full e2e red 2 runs out of 2 on two
   * different pointer actions, green 2 out of 2 without it. The gesture's own watcher already ends with the
   * gesture.
   */
  _onContentDetached({isMain} = {isMain: true}) {
    if (isMain)
      this._endGesture();
  }

  /**
   * Whether the page has begun a drag in this gesture: the gesture's `dragstart` was seen, or the drag is adopted.
   */
  _dragStarted() {
    return this._isDragging || !!this._dragGestureWatcher?.hasEvent('dragstart');
  }

  /**
   * The press of a gesture may open a popup of the browser window: the select dropdown, which the content process asks
   * for with Forms:ShowDropDown. The popup is not shown at once: it goes through `showing`, and its first layout comes
   * one refresh later, after the release of a click that Juggler sends a round trip behind its press. SelectParent
   * passes a mouseup on only when the popup's state is `open` (SelectParent.sys.mjs, the `mouseup` case), and the state
   * becomes `open` just before `popupshown`: a release sent in between is lost, and the page never sees the click's
   * mouseup. A real mouse is a human's time behind its press. So the press watches for the popup that opens, and the
   * release (_waitForPopupOfPress) waits on the condition, not on a time. Tooltips and popups that stay open by
   * themselves are not rolled up by a press and are not waited for.
   */
  _watchPopupOpenedByPress(win) {
    this._dropPopupWatch();
    const doc = win.document;
    const onShowing = event => {
      const popup = event.target;
      if (popup.localName === 'tooltip' || popup.getAttribute('noautohide') === 'true')
        return;
      this._popupOfPress = popup;
    };
    doc.addEventListener('popupshowing', onShowing, true);
    this._popupWatch = () => doc.removeEventListener('popupshowing', onShowing, true);
  }

  _dropPopupWatch() {
    const stop = this._popupWatch;
    this._popupWatch = null;
    this._popupOfPress = null;
    if (stop)
      stop();
  }

  /**
   * Until the popup that the press opened has said `popupshown`, bounded by POPUP_SHOWN_WAIT_MS. Nothing to wait for
   * when the press opened no popup, or the popup is already past `showing` (shown, or on its way out).
   */
  async _waitForPopupOfPress() {
    const popup = this._popupOfPress;
    this._dropPopupWatch();
    if (!popup || popup.state !== 'showing')
      return;
    const how = await new Promise(resolve => {
      let timer = null;
      const finish = result => {
        clearTimeout(timer);
        popup.removeEventListener('popupshown', onShown);
        popup.removeEventListener('popuphiding', onHiding);
        resolve(result);
      };
      const onShown = () => finish('shown');
      const onHiding = () => finish('hiding');
      popup.addEventListener('popupshown', onShown);
      popup.addEventListener('popuphiding', onHiding);
      timer = setTimeout(() => finish('expired'), POPUP_SHOWN_WAIT_MS);
    });
    if (how === 'expired') {
      const what = `popup ${popup.id || popup.localName} did not say popupshown within ${POPUP_SHOWN_WAIT_MS} ms of its press, the release goes on`;
      dump(`WARNING: ${what}\n`);
      tracePageHandler('page-handler', what, {popup: popup.id, state: popup.state});
    }
  }

  _disposeDragGestureWatcher() {
    if (!this._dragGestureWatcher)
      return;
    this._dragGestureWatcher.dispose();
    this._dragGestureWatcher = null;
  }

  /**
   * The gesture is over. Every piece of state that describes it ends here.
   *
   * ⛔ `_isDragging` DESCRIBES A GESTURE AND USED TO BE CLEARED ON A SUCCESS
   * PATH, which is the same defect the watcher had, one line away, and it
   * survived the fix that named it. The release cleared the flag as the last
   * statement of the drag branch, so anything that threw before it - a
   * `dragover` that never came back, a content side that found the session
   * already gone and raised on `session.dataTransfer` - left the flag TRUE with
   * no gesture to end it.
   *
   * A page in that state is not degraded, it is dead to the pointer: every
   * later `mousedown` returns at once, every `mousemove` is redirected to
   * the drag door, and the page sees neither `mouseover` nor a click.
   * Nothing recovers it, because the only two places that cleared the flag both
   * require being in a drag that ends well. [B216]
   */
  _endGesture() {
    const wasDragging = this._isDragging;
    this._isDragging = false;
    this._dragEntered = false;
    this._dragButtons = 0;
    this._disposeDragGestureWatcher();
    this._dropPopupWatch();
    // A drag session of the parent that the gesture did not end (a reload, a closed page, a release that was
    // refused) ends with the gesture, as undone: nothing was dropped. A session the door already ended is gone
    // from the service, and there is nothing to do. The service has one session for the whole browser: only a
    // gesture that was dragging can own it, and the parent session of another page's drag is not this one's to end.
    const session = wasDragging ? this._parentDragSession() : null;
    if (session) {
      try {
        session.endDragSession(false, 0);
      } catch (e) {
        // EndDragSessionImpl refuses exactly a session that is already over.
      }
    }
  }

  /**
   * The drag session of the parent process, if there is one: the single session of a drag of the page. The
   * content process starts the drag (the `dragstart` of the page) and the parent's first mouse move after it
   * begins this session; every drag event of the drag door belongs to it.
   */
  _parentDragSession() {
    return Cc["@mozilla.org/widget/dragservice;1"].getService(Ci.nsIDragService).getCurrentSession();
  }

  /**
   * A drag event through the drag door of the parent (`windowUtils.jugglerSendDragEvent`), at a point of the page that
   * `page.inBrowser` gave, with the <browser> it is relative to (the door makes the point of the window from the
   * parent's own matrix of that <browser>), its id kept as this page's own like a mouse event's.
   */
  _sendDragEvent(win, type, browser, x, y, modifiers, buttons) {
    return this._keepOwnEventId(win.windowUtils.jugglerSendDragEvent(type, browser, x, y, modifiers, buttons));
  }

  /**
   * The drag events of a move while the parent has its session: the `dragenter` once, then the `dragover`. The id of
   * the last one is what the command waits for.
   */
  _sendDragMove(win, browser, point, modifiers, buttons) {
    if (!this._dragEntered) {
      this._dragEntered = true;
      this._sendDragEvent(win, 'dragenter', browser, point.x, point.y, modifiers, buttons);
    }
    return this._sendDragEvent(win, 'dragover', browser, point.x, point.y, modifiers, buttons);
  }

  /**
   * Adopt the drag session if one was born anywhere in this gesture.
   *
   * ⛔ WHY THIS IS NOT INLINE IN THE `mousemove` HANDLER, WHERE IT USED TO BE.
   * `_isDragging` describes the whole gesture, but it was derived inside the
   * handler of a SINGLE event, from a watcher that the same call created and
   * disposed. That only holds while the dispatch is acknowledged: upstream sent
   * mouse events through `win.synthesizeMouseEvent`, which takes a completion
   * callback, and closed `sendEvents` with `await Promise.all(promises)` - so by
   * the time the check ran, the renderer had processed the event and `dragstart`
   * had already been observed. The comment saying "[mousemove] - always emitted.
   * This was awaited as part of `sendEvents` call" is that contract.
   *
   * This fork dispatches through `jugglerSendMouseEvent`, which has no
   * completion callback, so the await went away and only the comment stayed.
   * From then on `dragstart` could arrive after its watcher had been disposed,
   * and nothing would ever set `_isDragging`: every later move stayed a plain
   * `mousemove`, the release stayed a plain `mouseup`, and the drop was lost.
   *
   * Measured on a 480 px travel: delivered in 5 runs out of 6 when the events
   * were sent back to back, and in 0 out of 6 as soon as they were 5 ms apart -
   * because the gap is exactly where no watcher was alive to catch the news.
   * It is also why a travel of one single `mousemove` never worked while two
   * identical ones did: the second event existed only to give a late
   * `dragstart` a live watcher to land in. [B213]
   *
   * Giving the watcher the lifetime of the gesture removes the hole rather than
   * making it smaller, so WHEN the news arrives stops mattering.
   */
  async _adoptDragSessionIfStarted() {
    if (this._isDragging || !this._dragGestureWatcher)
      return;
    if (!this._dragGestureWatcher.hasEvent('dragstart'))
      return;
    const eventObject = await this._dragGestureWatcher.ensureEvent('juggler-drag-finalized');
    this._isDragging = eventObject.dragSessionStarted;
  }

  /**
   * Wait until the page's renderer has HANDLED mouse event `eventId`.
   *
   * ⛔ THE CONTRACT OF `Page.dispatchMouseEvent`, AND THE FORK HAD LOST IT. When
   * the command answers, the event has happened in the page: its listeners have
   * run, its hit test was made on the layout of that moment. Upstream kept this
   * by awaiting the completion callback of `synthesizeMouseEvent`; this fork
   * dispatches through `jugglerSendMouseEvent`, which has none, so the command
   * answered when the event was HANDED TO THE WIDGET. A mouse event then waits
   * in the content process - a press behind a coalesced move waits for the
   * refresh tick - while the client's next call, on another channel, can run
   * first. [B230], measured under load on Linux: a `mousedown` sent before a
   * `scrollIntoView` was hit-tested after it, 39 px off, on the gap between the
   * drag source and the drop zone, so the drag never started; and a script read
   * sent after a double click saw two clicks out of three. A low-level probe:
   * 3 reads in 300 before the press was handled. The element actions did not
   * show it only because `Page.pointerLanded` used to wait for this same ack
   * on its own; the pointer primitives (Selenium's ActionChains, pyppeteer's
   * Mouse, Playwright's page.mouse) asked nothing.
   *
   * The ack is the one [B217] added: PresShell notifies it AFTER handling the
   * event, and `FrameTree.whenEventHit` resolves on it. Waiting here, once, puts
   * every later call of every client behind the input, instead of each caller
   * remembering to ask - so the two places that did ask (`Page.pointerLanded`
   * and the release-time drag question, both with an `afterEventId`) are gone.
   *
   * With a `landingToken` (from `armLanding`, before the event was sent) the
   * answer also carries where the event of `type` LANDED, judged in the same
   * turn as the ack. Returns that landing, or null: no token, or a dialog
   * ended the wait.
   *
   * ⛔ A DIALOG ENDS THE WAIT. A click that opens `alert()` runs the dialog
   * inside its own handler, so the ack comes only once the dialog is closed -
   * and closing it is the client's job, after this command has answered. A
   * dialog already open means the content process is inside one: nothing it
   * receives now is handled until it closes, so there is nothing to wait for.
   *
   * ⛔ BOUNDED, AND A BOUND THAT EXPIRES IS AN ERROR, not an answer: the event
   * was sent and the page has not handled it, and saying "done" would bring the
   * defect back silently. Five seconds, as the other waits on this ack.
   */
  /**
   * An input event of a root: the ack of a mouse event (from whichever root the APZ hit test sent it to), and
   * the events the gestures wait for.
   */
  _onPageInputEvent(event, {rootId}) {
    // What a wheel notch was worth (StealthJugglerAck.h), said by every root of the process: the first answers the
    // notch in flight, the others find no one waiting.
    if (event.type === 'wheel') {
      this._wheelNotchWaiters?.shift()?.(event.pixels);
      return;
    }
    // An ack counts for this page when the event it names is one this page sent (a mouse event with no id is no ack).
    // The acks of one event come from EVERY root of the process that handled it, not from the one root it reached
    // (the notification is the process's, and each root hears it): a page with several iframes of one site has them
    // all in one process. The first ack to arrive is the first root's to answer, not the owner's, so the id stays
    // the page's, with the processes that acked it, for the acks still to come.
    this._ackedEvents = this._ackedEvents || new Map();
    if (event.jugglerEventId && (this._ownEventIds.has(event.jugglerEventId) || this._ackedEvents.has(event.jugglerEventId))) {
      if (event.jugglerEventId > this._lastHitEventId)
        this._lastHitEventId = event.jugglerEventId;
      this._ownEventIds.delete(event.jugglerEventId);
      let processes = this._ackedEvents.get(event.jugglerEventId);
      if (!processes)
        this._ackedEvents.set(event.jugglerEventId, processes = new Set());
      processes.add(event.pid);
      if (this._ackedEvents.size > 256)        // the same bound as the ids sent
        this._ackedEvents.delete(this._ackedEvents.keys().next().value);
      // What each root has answered: a root answers in the order it got the events, so its ack of a later id says it
      // is past the earlier ones (the event that has no ack of its own went to another root, or was folded into a later one).
      this._lastHitByRoot = this._lastHitByRoot || new Map();
      this._lastHitByRoot.set(rootId, Math.max(event.jugglerEventId, this._lastHitByRoot.get(rootId) || 0));
      for (const [rootToken, perType] of Object.entries(event.verdicts || {})) {
        this._landingVerdicts.set(rootId + ':' + rootToken, {id: event.jugglerEventId, perType});
        if (this._landingVerdicts.size > 16)   // an armed landing no event reads does not stay for good
          this._landingVerdicts.delete(this._landingVerdicts.keys().next().value);
      }
      for (const waiter of [...this._hitWaiters]) {
        if (this._ackEndsWait(waiter, event.jugglerEventId, rootId, event.pid)) {
          this._hitWaiters.delete(waiter);
          waiter.resolve();
        }
      }
    }
    // A drag is the main root's: the dragstart of an iframe in another process must not make the watcher of
    // the gesture believe the session is the top's.
    const isDragSignal = event.type === 'dragstart' || event.type === 'juggler-drag-finalized';
    if (!isDragSignal || rootId === this._contentChannel.mainRootId())
      this._pageEventSink.emit(event.type, event);
  }

  /**
   * The parent process's own notification of the ack of a mouse event: "<type> <id> <what the parent did>". "remote":
   * the event was posted to the content process, whose ack the wait is for. "chrome": the parent handled it and the
   * renderer of the page never sees it (a popup of the browser window took it): nothing will ack it.
   */
  _onParentMouseAck(subject, topic, info) {
    const [, id, what] = String(info).split(' ');
    if (what !== 'chrome' || !(+id > 0))
      return;
    this._chromeHandledEvents.add(+id);
    if (this._chromeHandledEvents.size > 256)       // the same bound as the ids sent
      this._chromeHandledEvents.delete(this._chromeHandledEvents.values().next().value);
  }

  // Was the event `id` handled by the browser window, with no content ack to come? Not for a page that lives in the
  // parent process (a <browser> that is not remote): its own frame tree acks in this process.
  _handledByTheBrowserWindow(id) {
    return this._chromeHandledEvents.delete(id) && !!this._pageTarget.linkedBrowser()?.isRemoteBrowser;
  }

  /**
   * A mouse event to the widget, its id kept as this page's own (see `_ownEventIds`).
   */
  _sendMouseEvent(win, ...args) {
    return this._keepOwnEventId(win.windowUtils.jugglerSendMouseEvent(...args));
  }

  _keepOwnEventId(id) {
    if (!id)           // 0 is no event: the door sent nothing (a press an open popup consumed)
      return id;
    this._ownEventIds.add(id);
    if (this._ownEventIds.size > 256)       // the ids of events that were never acked do not stay for good
      this._ownEventIds.delete(this._ownEventIds.values().next().value);
    return id;
  }

  // Does the ack `ackedId` of the root `rootId` (in the process `pid`) end the wait for the event `waiter.id`? The event
  // itself acked by the root the wait is for, or by a root of ANOTHER PROCESS (the event was handled there, the root of
  // the landing is not in that process and will not answer: there is no verdict, and the answer is that it did not
  // land). An ack of the event by another root of the owner's own process says nothing: every root of the process acks
  // it, and the owner's own ack, with the verdict of its landing, may still come. A later id counts for the event only
  // from the root the wait is for: the ack of a higher id from another root, which can come first, says nothing of
  // whether this root has handled it. A wait that is for no root (no landing was armed) is ended by any later id.
  // (Where the process of the root or of the ack is not known, any ack of the event ends it.)
  _ackEndsWait(waiter, ackedId, rootId, pid) {
    if (ackedId === waiter.id) {
      if (waiter.rootId === undefined || rootId === waiter.rootId)
        return true;
      return waiter.pid === undefined || pid === undefined || pid !== waiter.pid;
    }
    if (ackedId < waiter.id)
      return false;
    if (waiter.rootId === undefined)
      return true;
    return rootId === waiter.rootId || (waiter.rootIsMain && rootId === this._contentChannel.mainRootId());
  }

  // Has the root `owner.rootId` answered the event `id`, or one after it? Or has the event been acked from another
  // process than the owner's (then the owner will not answer: there is no verdict)?
  _ownerIsPast(owner, id) {
    const processes = this._ackedEvents && this._ackedEvents.get(id);
    if (processes) {
      if (owner.pid === undefined)
        return true;
      for (const pid of processes) {
        if (pid === undefined || pid !== owner.pid)
          return true;
      }
    }
    const last = this._lastHitByRoot;
    return !!last && (last.get(owner.rootId) || 0) >= id;
  }

  // Until the event `id` has been handled. `owner`: the armed landing it is for ({rootId}), if there is one.
  _whenInputHit(id, owner) {
    if (owner === undefined ? this._lastHitEventId >= id : this._ownerIsPast(owner, id))
      return Promise.resolve();
    const waiter = {id, resolve: null};
    if (owner !== undefined) {
      waiter.rootId = owner.rootId;
      waiter.pid = owner.pid;
      waiter.rootIsMain = owner.rootId === this._contentChannel.mainRootId();
    }
    return new Promise(resolve => {
      waiter.resolve = resolve;
      this._hitWaiters.add(waiter);
    });
  }

  /**
   * Where the event of `type` landed, as the root that owns the armed landing said it with its ack. Read once:
   * the armed entry of the mux is taken with it. A root that never acked this event (it went to another
   * document) has no verdict, and the answer is that it did not land.
   */
  _landingVerdict(eventId, type, muxToken) {
    if (!muxToken)
      return null;
    const armed = this._contentChannel.takeArmed(muxToken);
    if (!armed)
      return null;
    const key = armed.rootId + ':' + armed.rootToken;
    const entry = this._landingVerdicts.get(key);
    this._landingVerdicts.delete(key);
    if (entry && entry.id >= eventId && entry.perType[type])
      return entry.perType[type];
    return {type, landed: false, seen: 0, on: 'the event reached another document'};
  }

  /**
   * The press of a click and its release are tied in the order they ARRIVE, not in the order they pass the gate. The
   * press makes the record of its own ack here, on arrival, before any await: {handled, settle, rollup}. `handled` is
   * the promise that its ack has come, `settle` fills it (idempotent: the first value stays), `rollup` is the watch of
   * _watchRollupOfPress. The release takes the record of the press that arrived before it, and detaches it, so a second
   * release does not wait for the same press. A client that sends a click as one stroke does not wait for the reply of
   * the press, so the release is at the gate while the press is still on its way to the page; and in a double click the
   * second press arrives while the first release still waits for its instant, so the release must not read "the last
   * press" when it passes the gate: that is the second press, which waits behind the release.
   * Any other command has no record.
   */
  _pressOnArrival(type) {
    if (type === 'mousedown') {
      let settle;
      const handled = new Promise(resolve => { settle = resolve; });
      this._lastPress = {handled, settle, rollup: null};
      return this._lastPress;
    }
    if (type === 'mouseup') {
      const press = this._lastPress;
      this._lastPress = null;
      return press;
    }
    return null;
  }

  /**
   * However the press ended (an early return, an error, a command that never got to the page): its release is not left
   * waiting for it, and the watch of a rollup that no ack took is stopped.
   */
  _endPress(press) {
    press.rollup?.stop();
    press.rollup = null;
    press.settle();
  }

  /**
   * Armed when the gate has let the press go and it is about to be handed over, not when it arrived: the dropdown the
   * press finds open is the one at its delivery, and the watch of the press before it is not taken away while that
   * press's release still waits for it.
   */
  _watchRollupOfPress(press) {
    // The select dropdown is open (SelectParent gave the <browser> pointer-events none): a press on its anchor is
    // consumed by the door and rolls the dropdown up, which gives the <browser> its pointer events back. The hit test
    // of the compositor (APZ, WebRender) still has the <browser> as one that takes no event until a paint of the chrome
    // window carries the restored style: a release sent before that paint finds the top <browser> under it instead of
    // the frame, and goes to the wrong process. The watch is armed before the press, so no event is missed; it is read
    // by _pressAckOf (a press the door did not consume has no use for it).
    this._rollupPaint?.stop();
    this._rollupPaint = null;
    const win = this._pageTarget._window;
    const browser = this._pageTarget.linkedBrowser?.();
    if (browser?.style?.pointerEvents === 'none' && win?.windowUtils && win.document) {
      const doc = win.document;
      let baseline = null;     // the last transaction of the chrome window when the dropdown starts to hide
      let painted;
      const whenPainted = new Promise(resolve => { painted = resolve; });
      // In the capture phase, before SelectParent (popuphidden, at the popup) gives the pointer events back: every
      // transaction after this id is built after the style is restored.
      const onHidden = () => {
        if (baseline === null && browser.style.pointerEvents === 'none')
          baseline = win.windowUtils.lastTransactionId;
      };
      // MozAfterPaint is fired by nsPresContext::NotifyDidPaintForSubtree once the compositor has composited the
      // transaction (PresShellWidgetListener::DidCompositeWindow). The hit-testing tree of that transaction is queued
      // before the scene swap (WebRenderBridgeParent.cpp:1421-1423, APZUpdater::UpdateScrollDataAndTreeState) and the
      // transaction id is flushed only for a rendered epoch (FlushTransactionIdsForEpoch), so the tree has it.
      const onPaint = event => {
        if (baseline !== null && event.transactionId > baseline) {
          stop();
          painted();
        }
      };
      const stop = () => {
        doc.removeEventListener('popuphidden', onHidden, true);
        win.removeEventListener('MozAfterPaint', onPaint);
        painted();
      };
      doc.addEventListener('popuphidden', onHidden, true);
      win.addEventListener('MozAfterPaint', onPaint);
      this._rollupPaint = press.rollup = {stop, whenPainted};
    }
  }

  /**
   * What the release of `press` waits for: the ack of the event `id` the press was handed to the widget as, from the
   * root that handled it. For a press the door consumed (id 0, no ack comes) the paint of the chrome window that follows the
   * rollup of the select dropdown, or nothing when no dropdown was open. Nothing for a press that the browser window took (a
   * popup of the window: the content process never gets it, see `_handledByTheBrowserWindow`, which is not used here
   * because it takes the id out, and the press's own answer reads it after).
   */
  _pressAckOf(press, id) {
    const rollup = press.rollup;
    press.rollup = null;
    if (this._rollupPaint === rollup)
      this._rollupPaint = null;
    // A press the door consumed rolled the select dropdown up: its release waits for the paint that carries the restored
    // pointer events of the <browser> (see _watchRollupOfPress). Any other press has no use for the watch.
    if (!id)
      return rollup ? rollup.whenPainted : undefined;
    rollup?.stop();
    if (this._chromeHandledEvents.has(id) && this._pageTarget.linkedBrowser()?.isRemoteBrowser)
      return undefined;
    return this._whenInputHit(id);
  }

  /**
   * The release of a click goes to the widget only when its press has been handled by the page and the popup that press
   * opened (the select dropdown) has said `popupshown`: the content process asks the parent for the dropdown while it
   * handles the press, and a release that gets there first reaches the page as a real event (an extra pointerup, and the
   * page forgets the press, so no click comes). Called by the release while it holds the ticket of the gate, with the record
   * of the press that arrived before it (null when no press did: nothing to wait for but the popup). The first
   * wait is bounded as every wait on the page's input (5 s, a dialog ends it): when it passes, the log says so and the
   * release goes on.
   */
  async _holdReleaseForItsPress(press) {
    const handled = press?.handled;
    if (handled) {
      try {
        await this._awaitBounded(handled, 'the press of this release', {ms: 5000});
      } catch (e) {
        const what = 'the press of this release was not handled by the page within 5 s, the release goes on';
        dump(`WARNING: ${what}
`);
        tracePageHandler('page-handler', what, {});
      }
    }
    await this._waitForPopupOfPress();
  }

  async _awaitInputHandled(eventId, type, landingToken) {
    try {
      // A popup of the browser window took the event: the content process never gets it and no ack comes, so the
      // answer is now. Only an armed landing has an answer to give; a plain event answers null, as ever.
      if (this._handledByTheBrowserWindow(eventId)) {
        return landingToken
          ? {type, landed: false, seen: 0, on: 'handled by the browser window (a popup)'}
          : null;
      }
      // The root that owns the landing is the one whose ack is waited for (not read: the verdict is taken after).
      const owner = landingToken ? this._contentChannel.armedEntry(landingToken) : undefined;
      const outcome = await this._awaitBounded(this._whenInputHit(eventId, owner), 'mouse event ' + eventId);
      return outcome !== 'done' ? null : this._landingVerdict(eventId, type, landingToken);
    } finally {
      // A wait that ended on a dialog or on its bound read no verdict: the landing is not left in the mux.
      if (landingToken)
        this._contentChannel.takeArmed(landingToken);
    }
  }

  /**
   * `promise` bounded, as every wait on the page's input. A wait that confirms an input is an error when it expires (`what` did not happen: saying "done" would bring the defect back
   * silently), and it lasts as long as a client gives an action by default, 30 seconds: the time only tells an input that was lost from a page that answers, and on a loaded machine a page answers
   * late (thirty pages opened at once on four cores: up to 3.4 s, and one click of them went past the 5 s this was). The seconds are those this process ran. A wait that only delays an input, never confirms it, passes
   * `throwOnExpiry: false`, lasts 5 seconds and gets 'expired' back instead: the input still goes. A dialog ends the wait, because the process that would answer is inside it, and so does a
   * dialog already open; a page that closes ends it too, because nothing answers for it any more. Resolves to 'dialog' for a dialog, to 'closed' for a page that is gone, else to 'done'.
   */
  async _awaitBounded(promise, what, {throwOnExpiry = true, ms = throwOnExpiry ? 30000 : 5000} = {}) {
    if (this._pageTarget.dialogs().length)
      return 'dialog';
    if (this._disposed)
      return 'closed';
    let close;
    const closed = new Promise(resolve => { close = resolve; });
    (this._closeWaiters ||= new Set()).add(close);
    const offs = [];
    const dialogOpened = new Promise(resolve => {
      offs.push(helper.on(this._pageTarget, PageTarget.Events.DialogOpened, resolve));
    });
    // The bound counts the seconds this process ran: a turn of 2 s or more means its thread was stopped (run 51611016714), which says
    // nothing of the page, so the turn does not count, and a confirmation queued behind the timer is served before the last one ends.
    let timer;
    const expired = new Promise(resolve => {
      let turns = ms / 1000;
      const turn = () => {
        const began = ChromeUtils.now();
        timer = setTimeout(() => {
          if (ChromeUtils.now() - began < 2000)
            turns--;
          if (turns > 0)
            turn();
          else
            resolve('expired');
        }, 1000);
      };
      turn();
    });
    try {
      const outcome = await Promise.race([
        promise.then(() => 'done'),
        dialogOpened.then(() => 'dialog'),
        closed.then(() => 'closed'),
        expired,
      ]);
      if (outcome === 'expired' && throwOnExpiry)
        throw new Error('the page did not handle ' + what + ' within ' + ms / 1000 + ' s');
      return outcome;
    } finally {
      clearTimeout(timer);
      helper.removeListeners(offs);
      this._closeWaiters.delete(close);
    }
  }

  // A navigation to a page whose previous document stays in the back/forward cache keeps painting that document until
  // the new one is painted, and until then a point of the screen goes to the process of the OLD page: the input is lost.
  // A gesture waits, once for each frameLoader of a document of the top, for the document to say that it painted: an event, never a time. A
  // navigation or a close ends the wait (the content says so), a dialog too, and it has the bound of a wait that only delays an input.
  // It only delays the gesture: at the bound, or in a window that does not paint, the gesture goes (its own wait says if
  // it was lost) and the frameLoader is not seen painted, so the next gesture asks again.
  // A document still loading takes input as it does while it loads, and keys do not come here: they do not hit test.
  async _awaitFirstPaint() {
    const frameLoader = this._pageTarget._linkedBrowser.frameLoader;
    if (this._paintedFrameLoaders.has(frameLoader))
      return;
    let answer;
    const asked = this._contentPage.send('firstPaint').then(value => { answer = value; }, () => {});
    // A tab that crashed, or a root actor that left with no replacement, answers nothing: the channel keeps the request.
    const offs = [];
    const gone = new Promise(resolve => {
      offs.push(helper.on(this._pageTarget, PageTarget.Events.Crashed, resolve));
      offs.push(helper.on(this._pageTarget, PageTarget.Events.ContentDetached, ({isMain}) => isMain && resolve()));
    });
    let outcome;
    try {
      outcome = await this._awaitBounded(Promise.race([asked, gone]), 'the first paint of the document', {throwOnExpiry: false});
    } finally {
      helper.removeListeners(offs);
    }
    if (outcome !== 'done' || answer !== 'painted')
      return;
    if (await this._awaitWindowComposited())
      this._paintedFrameLoaders.add(frameLoader);
  }

  /**
   * The browser window keeps painting the old document until the new one's paint reaches it (BrowserParent::RecvDidUnsuppressPainting, which the content's answer
   * follows on the same channel), and input goes to what is on screen. So the gesture waits for the composite of the paint the window has pending now: one
   * MozAfterPaint, never a loop, as an animation of the window always has another paint pending. A window that does not paint (hidden, minimized) holds nothing.
   * True once the window is composited; false when it does not paint, at the bound, or when the wait ended some other way.
   */
  async _awaitWindowComposited() {
    const win = this._pageTarget._window;
    const utils = win.windowUtils;
    if (win.document.hidden || win.windowState === win.STATE_MINIMIZED)
      return false;
    let painted = false;
    const offs = [];
    const composited = new Promise(resolve => {
      const last = utils.lastTransactionId;
      if (!utils.isMozAfterPaintPending)
        return resolve();
      offs.push(helper.addEventListener(win, 'MozAfterPaint', event => {
        if (event.transactionId > last || !utils.isMozAfterPaintPending)
          resolve();
      }));
    });
    const gone = new Promise(resolve => {
      offs.push(helper.on(this._pageTarget, PageTarget.Events.Crashed, resolve));
      offs.push(helper.on(this._pageTarget, PageTarget.Events.ContentDetached, ({isMain}) => isMain && resolve()));
    });
    try {
      await this._awaitBounded(Promise.race([composited.then(() => { painted = true; }), gone]), 'the paint of the browser window',
          {throwOnExpiry: false});
    } finally {
      helper.removeListeners(offs);
    }
    return painted;
  }

  async ['Page.dispatchTapEvent']() {
    helper.requireTouchScreen();
    throw new Error('tap is not implemented: the browser cannot yet make a touch as a finger on the screen makes it; use click().');
  }

  /**
   * The page's CSS pixels, as this window counts them.
   *
   * Points on this protocol are in the page's CSS pixels, while the mouse, the drag and the wheel are dispatched through
   * this chrome window (jugglerSendMouseEvent, jugglerSendDragEvent, jugglerSendWheelEvent), which take chrome CSS
   * pixels. THE ONLY PLACE THAT CONVERSION IS WRITTEN. Device scaling needs nothing here, the native dispatch applies
   * it; browser zoom does, and the factor is the zoom IN EFFECT in the content process, not the requested
   * `BrowsingContext.fullZoom`: Firefox rounds it to whole app units per device pixel, so a site saved at 110% (the
   * first Ctrl++ step) is 1.0909 there. Multiplying by 1.1 put a click 15 px off at x = 1740; without any factor, 145 px.
   *
   * The point stays relative to the <browser>: WHERE THE <browser> IS IN THE WINDOW IS NOT READ HERE. The doors make the
   * point of the window in C++, in the call that sends the event, from the matrix the parent hands the event to the
   * page with (BrowserParent::TransformChildToParent, whose inverse is TransformParentToChild): the layout of the chrome
   * read here (getBoundingClientRect) is of another instant than that matrix, which follows the last paint, and while
   * the <browser> moves in the chrome (a notification bar slides in above it) the page received a point other than the
   * one asked for.
   */
  async _pagePixels() {
    const browser = this._pageTarget._linkedBrowser;
    const { zoom } = await this._contentPage.send('effectiveZoom');
    return {
      // The <browser> the points of `inBrowser` are relative to: what the doors take with them.
      browser,
      // Whether the point is inside the page's viewport (the size of the <browser>, not its place).
      contains: (x, y) => {
        const rect = browser.getBoundingClientRect();
        return x >= 0 && y >= 0 && x * zoom <= rect.width && y * zoom <= rect.height;
      },
      // The point in chrome CSS pixels relative to the <browser>.
      inBrowser: (x, y) => ({ x: x * zoom, y: y * zoom }),
    };
  }

  async ['Page.dispatchMouseEvent'](options) {
    // [B299] The command takes its place in the order of the page's input on arrival, before any await, and its birth
    // if it carries a stroke. _dispatchMouseEvent passes the gate and releases the ticket; the finally is for a command
    // that never gets there (an error before it), so the ones after it are never held. The press makes its record and
    // the release takes the one of its press in the same turn (_pressOnArrival), so they are tied in the order they
    // arrived, whatever the gate does with them.
    const ticket = this._inputGate().enter(options);
    const press = this._pressOnArrival(options.type);
    try {
      try {
        // The element this event is meant for, held by the content process BEFORE
        // anything is sent: the event's handler may take it away. [B230]
        const armed = options.landsOn ? await this._contentPage.send('armLanding', options.landsOn) : null;
        try {
          return await this._dispatchMouseEvent(options, armed, ticket, press);
        } finally {
          // However the command ended (an early return, an error, a dialog, the bound): the mux keeps no landing of it.
          if (armed)
            this._contentChannel.takeArmed(armed.token);
        }
      } finally {
        ticket.release();
      }
    } finally {
      // A press that ended before it was handed over (armLanding or _pagePixels threw): its release waits for nothing.
      if (options.type === 'mousedown')
        this._endPress(press);
    }
  }

  _inputGate() {
    if (!this._inputGateOfPage) {
      this._inputGateOfPage = new StrokeBirth({
        now: () => ChromeUtils.now(),
        sleep: ms => new Promise(resolve => setTimeout(resolve, ms)),
      });
    }
    return this._inputGateOfPage;
  }

  // A command that is not delivered here (a key, insertText: the content process does) still takes its place after the
  // mouse and the wheel of the page that wait, and, for an event of a stroke, waits for its instant. Answers with the
  // ticket, past the gate: born() is the instant of its stroke or null, birthToDeclare() the birth of the command.
  async _passInputGate(options) {
    const ticket = this._inputGate().enter(options);
    try {
      if (ticket.mustWait())
        await ticket.due();
      return ticket;
    } finally {
      ticket.release();
    }
  }

  async _dispatchMouseEvent({type, x, y, button, clickCount, modifiers, buttons, latency}, armed, ticket, press) {
    const win = this._pageTarget._window;
    // [B299] An event of a stroke is born where the client's plan puts it, however late it is delivered. It passes the
    // gate of the page here: after the commands before it, and, if early, after its instant (outside the activation,
    // which must not be held for it). Released before the event is handed over and before any wait for an answer.
    //
    // A release is the exception: it holds the ticket until the press it ends has been handled by the page and the popup
    // that press opened has been shown (_holdReleaseForItsPress). The client sends the press and the release without
    // waiting for the reply of the press, so the gate is the only place where the release can be kept behind the press:
    // the command after the release (a double click's second press) waits behind it, as it does for any early event.
    // The record of the press was made on arrival and is the release's own (`press`): the release waits for the ack of
    // the press that came before it, never for one that waits behind it.
    //
    // The geometry of the page is read here, once the event is born and while the ticket is still held (so the one
    // after it reads after this one, as it was): the zoom and the size of the <browser> of the instant of the birth,
    // never those of the arrival, which a navigation or a resize while the event waited has changed.
    let page;
    try {
      if (ticket.mustWait())
        await ticket.due();
      if (type === 'mouseup')
        await this._holdReleaseForItsPress(press);
      page = await this._pagePixels();
    } finally {
      ticket.release();
    }
    if (type === 'mousedown')
      this._watchRollupOfPress(press);
    // The id of the last mouse event handed to the widget, which the renderer
    // acks once it has handled it: the command answers after that ack. [B230]
    let lastEventId = 0;
    // False only for the move sent off the web content (below): the renderer of
    // the page never handles it, so there is no ack to wait for.
    let landsInPage = true;
    // True for a move the door dropped because the pointer stays on its pixel:
    // nothing will reach the page, so there is nothing to wait for or to judge.
    let dropped = false;
    const sendEvents = async (types, {beginsDrag = false} = {}) => {
      // ⛔ NO APZ FLUSH HERE, AND NO SCROLL OF THE <browser> BEFORE IT. Upstream
      // Juggler scrolled the <browser> into the chrome window
      // (scrollRectIntoViewIfNeeded) and then waited for `apz-repaints-flushed`
      // so that scroll reached the main thread before the point was computed.
      // In this tree no binding of Element declares that method (B184), so the
      // scroll never ran and the flush waited for an update that never came.
      // And the wait had no bound: flushApzRepaints() answers true once it has
      // SENT the request, and the compositor drops it in silence when its
      // bridge is not initialized or the layer tree is gone - test-only code on
      // desktop (APZCTreeManager::FlushApzRepaints) - which stopped the
      // activation chain, and with it the input of every tab, for good. The
      // page's own scrolling lives in its process, which this window's flush
      // never touched.
      const point = page.inBrowser(x, y);

      for (const type of types) {
        lastEventId = this._sendMouseEvent(win,
          type,
          page.browser /* the point is relative to it: the door makes the point of the window */,
          point.x,
          point.y,
          button,
          clickCount,
          modifiers,
          buttons,
          ticket.birthToDeclare(latency) /* [B299] born at this instant */,
          beginsDrag
        );
        dropped = !lastEventId && type === 'mousemove';
        // Id 0: the door consumed the press (an open popup took it); the events that follow it in this call are not sent.
        if (!lastEventId)
          break;
      }
    };

    // We must switch to proper tab in the tabbed browser so that
    // 1. Event is dispatched to a proper renderer.
    // 2. We receive an ack from the renderer for the dispatched event.
    // A release, and a move with a button held, go on with a gesture: they bring nothing to the front that the gesture
    // put behind (activateAndRun). The held button keeps the mouse on the window it was pressed in, so they are still
    // sent to it.
    const goesOn = type === 'mouseup' || (type === 'mousemove' && !!buttons);
    const activated = this._pageTarget.activateAndRun(async () => {
      await this._awaitFirstPaint();
      // The popups of the browser window are not closed here. The door (jugglerSendMouseEvent) runs the decision of
      // the platform's own rollup for a press (nsWindow::DealWithPopups): a press outside the open popup closes it
      // and reaches the page, a left press on the anchor of the select dropdown is consumed, and the door answers
      // with the event id 0: nothing was sent, no ack will come. The release that follows is sent as ever.

      // If someone asks us to dispatch mouse event outside of viewport, then we normally would drop it.
      if (!page.contains(x, y)) {
        // A drag never reaches the tab strip: while one is on (the page has begun it), the move that leaves the page
        // is dropped like every other event outside it, instead of being the move off the web content below, which
        // would be a mouse move of the window's corner for the parent session to carry.
        if (type !== 'mousemove' || this._dragStarted())
          return;

        // A special hack: if someone tries to do `mousemove` outside of
        // viewport coordinates, then move the mouse off from the Web Content.
        // This way we can eliminate all the hover effects.
        landsInPage = false;
        lastEventId = this._sendMouseEvent(win,
          'mousemove',
          null /* no <browser>: the point is one of the chrome itself */,
          0 /* x */,
          0 /* y */,
          button,
          clickCount,
          modifiers,
          buttons,
          ticket.birthBefore(latency) /* [B299] born at this instant */
        );
        return;
      }

      if (type === 'mousedown') {
        if (this._isDragging)
          return;

        // The gesture starts here, so the watcher for it starts here. Which of
        // the events between this press and the release carries the `dragstart`
        // is not ours to predict, and it used to be predicted.
        this._disposeDragGestureWatcher();
        this._dragGestureWatcher = new EventWatcher(
            this._pageEventSink, ['dragstart', 'juggler-drag-finalized'],
            this._pendingEventWatchers);

        // The press of a right click is a mousedown and nothing else: Windows sends the contextmenu after the release
        // (WM_CONTEXTMENU follows WM_RBUTTONUP), so the page sees mousedown, mouseup, auxclick, contextmenu, which is
        // what the release below sends.
        this._watchPopupOpenedByPress(win);
        await sendEvents(['mousedown']);
        // The ack of the press is what its release waits for (_holdReleaseForItsPress).
        press.settle(this._pressAckOf(press, lastEventId));
        // A press the door consumed has no gesture: nothing reached the page, so no `dragstart` can come from it.
        if (!lastEventId)
          this._disposeDragGestureWatcher();
        return;
      }

      if (type === 'mousemove') {
        this._lastMousePosition = { x, y };
        // Before deciding what this move is, catch up: the drag may have been
        // born during an earlier call, or in the gap between two of them.
        await this._adoptDragSessionIfStarted();
        if (this._isDragging) {
          // The page has begun a drag; its session is the parent's. Until the parent has one, this move is a mouse
          // move of the window like any other: the parent's drag gesture starts its session on it
          // (EventStateManager::GenerateDragGesture). Then the drag door's events carry the drag, to whichever
          // process owns the point; the id of the last one is what the command waits for.
          if (!this._parentDragSession())
            await sendEvents(['mousemove']);
          if (this._parentDragSession()) {
            // The buttons the gesture holds, which the platform reads at each event of the drag.
            this._dragButtons = buttons;
            lastEventId = this._sendDragMove(win, page.browser, page.inBrowser(x, y), modifiers, buttons);
          }
          return;
        }

        /* STEALTHFOX_HUMANIZE_HOOK: expand mousemove into a Bezier trajectory. */
        if (_stealthfoxHumanize.enabled()) {
          const path = _stealthfoxHumanize.trajectory(
              this._humanizeFromX || 0, this._humanizeFromY || 0,
              x, y, _stealthfoxHumanize.maxTimeS());
          const stepDelayMs = _stealthfoxHumanize.stepMs();
          for (let i = 1; i < path.length - 1; i++) {
            const [px, py] = path[i];
            if (!page.contains(px, py)) continue;
            const point = page.inBrowser(px, py);
            try {
              lastEventId = this._sendMouseEvent(win, 'mousemove', page.browser,
                  point.x, point.y, button, clickCount, modifiers, buttons, ticket.birthBefore(latency), false);
            } catch (e) { /* ignore per-step errors */ }
            // Jittered inter-sample delay: a real human's pointer dt is non-uniform;
            // a fixed stepMs was a behavioral tell. Gaussian around stepMs.
            //
            // The floor is ONE FRAME at 60 Hz, not 2 ms. Firefox coalesces
            // mousemove at the refresh rate, so a page on a real 60 Hz display
            // cannot see two of them 2 ms apart: that floor produced intervals
            // no real hardware generates. Measured 2026-08-24 with stepMs=10:
            // 79% of the dt below 16.7 ms, minimum 2 ms. The wrapper's Python
            // generator, which is the default path and the reference, gives a
            // mean of 31.9 ms and a minimum of 16 on the same movement.
            const d = Math.max(16, Math.round(_stealthfoxHumanize._gauss(stepDelayMs, stepDelayMs * 0.4)));
            await new Promise(r => setTimeout(r, d));
          }
          this._humanizeFromX = x;
          this._humanizeFromY = y;
        }
        await sendEvents(['mousemove']);

        // And catch up again, in case this move is the one that gave birth to
        // the drag. `sendEvents` does NOT wait for the renderer here - see
        // `_adoptDragSessionIfStarted` - so this check can miss, and the gesture
        // watcher is what makes a miss harmless instead of final.
        await this._adoptDragSessionIfStarted();
        return;
      }

      if (type === 'mouseup') {
        // The press has been handled and the popup it opened is shown before the release goes: the wait is at the gate
        // (_holdReleaseForItsPress), where it holds the commands behind the release.
        // The right button: the mouseup, then the contextmenu, as Windows sends it. The `auxclick` of a right release is
        // the engine's own, made after the mouseup (EventStateManager), so it comes between the two.
        const releaseEvents = button === 2 ? ['mouseup', 'contextmenu'] : ['mouseup'];
        // The last chance to notice, and what the watcher holds here is
        // complete: every move of this gesture was answered only once the page
        // had handled it (`_awaitInputHandled`), and a `dragstart` it caused
        // reached this process ahead of that answer, on the same channel. So a
        // drag born by the last move is seen here, and the question this used
        // to ask the content process at this point ([B213]) closed a gap that
        // no longer exists. [B230]
        await this._adoptDragSessionIfStarted();
        try {
          if (this._isDragging) {
            // The release reaches the parent before it ended the content's wait: with no parent session yet, one
            // move at the release point begins it, as a real mouse's last move does.
            if (!this._parentDragSession())
              await sendEvents(['mousemove'], {beginsDrag: true});
            if (this._parentDragSession()) {
              // The last `dragover`, at the release point, handled by the page before the answer is read: the
              // drop effect the page chose comes from the page's own process to the parent session.
              const point = page.inBrowser(x, y);
              // The platform reads the buttons at each event: the last `dragover` is before the release, and holds
              // the button the command releases; the drop and the exit come after it and do not.
              const released = [1, 4, 2, 8, 16][button] || 0;
              const overId = this._sendDragMove(win, page.browser, point, modifiers, (buttons || 0) | released);
              lastEventId = overId;
              await this._awaitInputHandled(overId, 'dragover', 0);
              // As the platform's drag loop: a drop when the target accepted (a drop effect), the exit of the
              // target when it did not. Each ends the session, and the session ends the drag of the source
              // in its own process.
              const dropEffect = this._parentDragSession()?.dataTransfer?.dropEffect;
              lastEventId = this._sendDragEvent(win, dropEffect !== 'none' ? 'drop' : 'dragexit', page.browser, point.x, point.y,
                  modifiers, (buttons || 0) & ~released);
              // NOTE:
              // - 'drop' event might not be dispatched at all, depending on dropAction.
              // - 'dragend' reaches the source from the session's end, in the source's process, and
              //   might not at all if the source element was removed during the drag.
            } else {
              // The parent never began a session: its release stops its gesture and tells every process that
              // started a drag to stop it (EventStateManager::StopTrackingDragGesture).
              await sendEvents(releaseEvents);
            }
          } else {
            await sendEvents(releaseEvents);
          }
        } finally {
          // The gesture is over either way - including when the branch above
          // threw - so everything that describes it ends here.
          this._endGesture();
        }
        return;
      }
    }, { muteNotificationsPopup: true, goesOn });
    // However the press's turn of the activation ended (a return, an error), its release is not left waiting for it.
    if (type === 'mousedown')
      activated.then(() => this._endPress(press), () => this._endPress(press));
    await activated;
    if (!lastEventId || !landsInPage) {
      if (!armed || dropped)
        return {};
      return { landing: { type, landed: false, seen: 0,
                          on: landsInPage ? 'no mouse event was dispatched' : 'a point outside the page' } };
    }
    const landing = await this._awaitInputHandled(lastEventId, type, armed ? armed.token : 0);
    return landing ? { landing } : {};
  }

  async ['Page.dispatchWheelEvent']({x, y, button, notchX, notchY, modifiers, latency, stroke, at}) {
    // [B301] as for the mouse: the place in the order on arrival, before any await.
    const ticket = this._inputGate().enter({stroke, at, latency});
    try {
      return await this._dispatchWheelEvent({x, y, notchX, notchY, modifiers, latency}, ticket);
    } finally {
      ticket.release();
    }
  }

  // One notch of the wheel of a mouse: 3 lines on one axis and one tick, as WinMouseScrollHandler makes it (a mouse
  // never turns on both axes in one event). Answers with the CSS pixels the notch is worth in the box under the point,
  // which the content process says once it has dispatched it (StealthJugglerAck.h): the client counts the notches of its
  // distance with them and sends the others, at its own rhythm. 0 when the page got no wheel: a popup consumed it, the
  // point is outside the page, a dialog, a page that closed.
  //
  // Only a notch sent alone (no `stroke`/`at`) waits for those pixels: the client reads no other reply. A slow page
  // coalesces the wheels of a series (BrowserChild::MaybeCoalesceWheelEvent), so two notches are dispatched once and
  // say their pixels once, and a second waiter would sit until its bound; one waiter at a time also keeps the replies of
  // the roots in order. A page of the parent process (about:config) says nothing, so nothing waits for it.
  async _dispatchWheelEvent({x, y, notchX, notchY, modifiers, latency}, ticket) {
    if (![-1, 0, 1].includes(notchX) || ![-1, 0, 1].includes(notchY) || Math.abs(notchX) + Math.abs(notchY) !== 1)
      throw new Error('a wheel event is one notch of one axis: one of notchX and notchY is -1 or 1, the other 0');
    const deltaMode = 1; // WheelEvent.DOM_DELTA_LINE
    const deltaX = 3 * notchX;
    const deltaY = 3 * notchY;

    // [B301] as for the mouse: after the commands before it, and, if early, after its instant, outside the activation.
    // The geometry is read after the instant, as for the mouse: the one of the wheel's birth, not of its arrival.
    let page;
    try {
      if (ticket.mustWait())
        await ticket.due();
      page = await this._pagePixels();
    } finally {
      ticket.release();
    }
    let delivered;
    const deliveredP = new Promise(resolve => { delivered = resolve; });
    let worth;
    const worthP = new Promise(resolve => { worth = resolve; });
    let pixels = 0;
    const waiter = value => { pixels = value; worth(); };
    const answers = !ticket.tagged && !!page.browser.isRemoteBrowser;
    let consumed = false;
    try {
      await this._pageTarget.activateAndRun(async () => {
        await this._awaitFirstPaint();
        // The point relative to the <browser>; the door makes the point of the window. No scroll and no APZ flush
        // before it: see Page.dispatchMouseEvent.
        const point = page.inBrowser(x, y);

        const win = this._pageTarget._window;

        // Before the door: the content process may say what the notch is worth before the delivery is called.
        if (answers)
          (this._wheelNotchWaiters ||= []).push(waiter);

        // The door decides the rollup and sends the wheel (Mozilla's sendWheelEvent) in one call. The wheel with a select
        // dropdown or a context menu open is consumed, as the platform's rollup consumes it (nsWindow::DealWithPopups):
        // the page sees no event, nothing scrolls, and the popup stays (the autocomplete list rolls up on it). Nothing
        // is sent then, so no delivery will be called.
        consumed = win.windowUtils.jugglerSendWheelEvent(
          page.browser,
          point.x,
          point.y,
          deltaX,
          deltaY,
          0 /* deltaZ */,
          deltaMode,
          modifiers,
          deltaX /* lineOrPageDeltaX */,
          deltaY /* lineOrPageDeltaY */,
          win.windowUtils.WHEEL_EVENT_ASYNC_ENABLED /* the APZ hit test: an iframe of another process gets the wheel */,
          delivered /* called once the process the event went to has dispatched it */,
          ticket.birthToDeclare(latency) /* [B301] born at this instant */);
      }, { muteNotificationsPopup: true });
      if (consumed)
        return {pixels};
      // Outside the activation, as the ack of a mouse event: the chain of inputs is not held while the page scrolls.
      const outcome = await this._awaitBounded(deliveredP, 'the wheel event');
      // The two messages of the content process have no order between them.
      if (answers && outcome === 'done' && page.contains(x, y))
        await this._awaitBounded(worthP, 'the pixels of the wheel notch', {throwOnExpiry: false});
      return {pixels};
    } finally {
      const at = this._wheelNotchWaiters?.indexOf(waiter) ?? -1;
      if (at >= 0)
        this._wheelNotchWaiters.splice(at, 1);
    }
  }

  // Same class as `Page.dispatchKeyEvent` above, and the same reason: it is
  // input reaching the page, so it must find the window focused.
  async ['Page.insertText']({text, latency, stroke, at}) {
    const ticket = await this._passInputGate({stroke, at, latency});
    return await this._pageTarget.activateAndRun(async (activated, cameForward) => {
      const root = await this._rootForInput(cameForward);
      const born = this._keyBirth(this._pageTarget, ticket, latency);
      return this._contentChannel.sendTo(root, 'page', 'insertText', {text, born});
    });
  }

  async ['Page.handleDialog']({dialogId, accept, promptText}) {
    const dialog = this._pageTarget.dialog(dialogId);
    if (!dialog)
      throw new Error('Failed to find dialog with id = ' + dialogId);
    if (accept)
      dialog.accept(promptText);
    else
      dialog.dismiss();
  }

  async ['Page.setInterceptFileChooserDialog']({ enabled }) {
    return await this._pageTarget.setInterceptFileChooserDialog(enabled);
  }

  async ['Page.sendMessageToWorker']({workerId, message}) {
    const worker = this._workers.get(workerId);
    if (!worker)
      throw new Error('ERROR: cannot find worker with id ' + workerId);
    return await worker.sendMessage(JSON.parse(message));
  }

  async ['Page.startScreencast'](options) {
    return await this._pageTarget.startScreencast(options);
  }

  async ['Page.screencastFrameAck'](options) {
    this._pageTarget.screencastFrameAck(options);
  }

  async ['Page.stopScreencast']() {
    this._pageTarget.stopScreencast();
  }
}
