/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";

const Ci = Components.interfaces;
const Cr = Components.results;
const Cu = Components.utils;

const {Helper} = ChromeUtils.importESModule('resource://gre/modules/juggler/Helper.js');
const {NetUtil} = ChromeUtils.importESModule('resource://gre/modules/NetUtil.sys.mjs');
const {setTimeout} = ChromeUtils.importESModule('resource://gre/modules/Timer.sys.mjs');
// A diagnostic trace, off unless the parent's environment asks for it (Trace.js). Tolerant: a file loaded
// where there is no Gecko (a node test) traces nothing.
let tracePageAgent = () => {};
try {
  const tracePageAgentModule = ChromeUtils.importESModule('resource://gre/modules/juggler/Trace.js');
  if (tracePageAgentModule && typeof tracePageAgentModule.trace === 'function')
    tracePageAgent = (...args) => { try { tracePageAgentModule.trace(...args); } catch (e) {} };
} catch (e) {}

const dragService = Cc["@mozilla.org/widget/dragservice;1"].getService(
  Ci.nsIDragService
);
const scroller = Cc["@mozilla.org/juggler/scroll;1"].getService(Ci.nsIJugglerScroll);
const frameNames = Cc["@mozilla.org/juggler/frame-name;1"].getService(Ci.nsIJugglerFrameName);
const obs = Cc["@mozilla.org/observer-service;1"].getService(
  Ci.nsIObserverService
);

const helper = new Helper();

// The <input> types besides the text fields that hold a value a user sets by
// typing or picking, and so take `setUserInput`.
// The key values the text input processor keeps a state for (WidgetKeyboardEvent::GetModifierForKeyName).
const MODIFIER_KEYS = new Set(['Alt', 'AltGraph', 'CapsLock', 'Control', 'Fn', 'FnLock', 'Meta', 'NumLock', 'OS',
  'ScrollLock', 'Shift', 'Symbol', 'SymbolLock']);
const kUserValueTypes = new Set(['number', 'date', 'time', 'datetime-local', 'month', 'week', 'color', 'range']);

class WorkerData {
  constructor(pageAgent, browserChannel, worker) {
    this._workerRuntime = worker.channel().connect('runtime');
    this._browserWorker = browserChannel.connect(worker.id());
    this._worker = worker;
    const emit = name => {
      return (...args) => this._browserWorker.emit(name, ...args);
    };
    this._eventListeners = [
      worker.channel().register('runtime', {
        runtimeConsole: emit('runtimeConsole'),
        runtimeExecutionContextCreated: emit('runtimeExecutionContextCreated'),
        runtimeExecutionContextDestroyed: emit('runtimeExecutionContextDestroyed'),
      }),
      browserChannel.register(worker.id(), {
        evaluate: (options) => this._workerRuntime.send('evaluate', options),
        callFunction: (options) => this._workerRuntime.send('callFunction', options),
        getObjectProperties: (options) => this._workerRuntime.send('getObjectProperties', options),
        disposeObject: (options) => this._workerRuntime.send('disposeObject', options),
      }),
    ];
  }

  dispose() {
    this._workerRuntime.dispose();
    this._browserWorker.dispose();
    helper.removeListeners(this._eventListeners);
  }
}

export class PageAgent {
  constructor(browserChannel, frameTree) {
    this._browserChannel = browserChannel;
    this._browserPage = browserChannel.connect('page');
    // What the parent needs of this process to keep the navigations of the page: it assigns the ids and says
    // started, committed, aborted (FrameNavigations). This process says what only it sees.
    this._browserChannel = browserChannel;
    this._framesChannel = browserChannel.connect('frames');
    this._frameTree = frameTree;
    this._runtime = frameTree.runtime();
    // The browsing contexts of the attached child frames whose <iframe> this agent watches (_watchFrameName).
    this._namedFrames = new Set();

    this._workerData = new Map();
    // The document of this root is in the back-forward cache: its workers were said ended (enterCache) and are said
    // again when it is the current document again (leaveCache).
    this._inCache = false;
    // Elements pointer events are meant for, resolved BEFORE the events are
    // sent and read when the page has handled them (`_armLanding`). [B230]
    this._armedLandings = new Map();
    // The events of each type that had reached this tree when the landing was armed: a landing counts only if one came after.
    this._armedSeen = new Map();
    this._lastLandingToken = 0;

    const docShell = frameTree.mainFrame().docShell();
    this._docShell = docShell;

    // Before the frames are reported: watching one says its name at once.
    const stopHearingNames = helper.addObserver(this._onFrameName.bind(this), 'juggler-frame-name');

    // Dispatch frameAttached events for all initial frames
    for (const frame of this._frameTree.frames())
      this._reportFrame(frame);

    // The contexts first, then the workers: the parent takes `runtimeExecutionContextsCleared` as "these agents
    // start over" and ends the workers it knew of this root, so the ones said after it are the ones that are here.
    this._reportExecutionContexts();
    this._reportWorkers();

    if (this._frameTree.isPageReady()) {
      const mainFrame = this._frameTree.mainFrame();
      this._browserPage.emit('pageReady', {frameId: mainFrame.id()});
      const domWindow = mainFrame.domWindow();
      const document = domWindow ? domWindow.document : null;
      const readyState = document ? document.readyState : null;
      // Sometimes we initialize later than the first about:blank page is opened.
      // In this case, the page might've been loaded already, and we need to issue
      // the `DOMContentLoaded` and `load` events.
      if (mainFrame.url() === 'about:blank' && readyState === 'complete')
        this._emitAllEvents(this._frameTree.mainFrame());
    }

    this._eventListeners = [
      stopHearingNames,
      helper.addObserver(this._linkClicked.bind(this, false), 'juggler-link-click'),
      helper.addObserver(this._linkClicked.bind(this, true), 'juggler-link-click-sync'),
      // 'file-input-picker-opening' is the observer Gecko ALREADY notifies by
      // itself, with the element as the subject (upstream uses it for WebDriver
      // BiDi). This used to be 'juggler-file-picker-shown', a name that
      // appeared on this ONE line in the whole tree: nothing ever notified it,
      // so `page.on('filechooser')` could not fire. Listening to upstream's
      // instead of inventing our own removes a divergence at every rebase; the
      // only thing our C++ adds is NOT opening the native dialog while
      // interception is on.
      helper.addObserver(this._filePickerShown.bind(this), 'file-input-picker-opening'),
      helper.on(this._frameTree, 'frameattached', this._onFrameAttached.bind(this)),
      helper.on(this._frameTree, 'framedetached', this._onFrameDetached.bind(this)),
      helper.on(this._frameTree, 'navigationstarted', this._onNavigationStarted.bind(this)),
      helper.on(this._frameTree, 'documentinserted', this._onDocumentInserted.bind(this)),
      helper.on(this._frameTree, 'navigationcommitted', this._onInitialDocumentCommitted.bind(this)),
      helper.on(this._frameTree, 'navigationcommitted', () => this._pruneArmedLandings()),
      // A document restored from the back-forward cache is loaded
      // already: its two lifecycle events fired the first time round and
      // will not fire again, so they are reported here or a caller waits
      // for something that can never arrive.
      helper.on(this._frameTree, 'documentrestored', this._onDocumentRestored.bind(this)),
      helper.on(this._frameTree, 'navigationaborted', this._onNavigationAborted.bind(this)),
      helper.on(this._frameTree, 'samedocumentnavigation', this._onSameDocumentNavigation.bind(this)),
      helper.on(this._frameTree, 'pageready', () => this._browserPage.emit('pageReady', {frameId: this._frameTree.mainFrame().id()})),
      helper.on(this._frameTree, 'workercreated', this._onWorkerCreated.bind(this)),
      helper.on(this._frameTree, 'workerdestroyed', this._onWorkerDestroyed.bind(this)),
      helper.on(this._frameTree, 'websocketcreated', event => this._browserPage.emit('webSocketCreated', event)),
      helper.on(this._frameTree, 'websocketopened', event => this._browserPage.emit('webSocketOpened', event)),
      helper.on(this._frameTree, 'websocketframesent', event => this._browserPage.emit('webSocketFrameSent', event)),
      helper.on(this._frameTree, 'websocketframereceived', event => this._browserPage.emit('webSocketFrameReceived', event)),
      helper.on(this._frameTree, 'websocketclosed', event => this._browserPage.emit('webSocketClosed', event)),
      helper.on(this._frameTree, 'inputevent', inputEvent => {
        // The verdict of every armed landing is read in the turn of the ack: FrameTree emits the event
        // synchronously, and the record of where the event landed is the one this event wrote. The parent
        // aggregates the acks of every root and reads the verdict of the root that owns the landing.
        if (inputEvent.jugglerEventId)
          inputEvent.verdicts = this._landingVerdictsFor();
        // The ack is heard by every root of the process that handled the event, not by the one it reached: the page
        // handler tells the root of the landing from the others by the process.
        inputEvent.pid = Services.appinfo.processID;
        this._browserPage.emit('pageInputEvent', inputEvent);
        if (inputEvent.type === 'dragstart') {
          // After the dragStart event is dispatched and handled by Web,
          // it might or might not create a new drag session, depending on its preventing default.
          //
          // [B212]: this `setTimeout(0)` LOOKS like the race that loses the
          // drop, and it was tested as such - the engine was made to report
          // `dragStarted` from EventStateManager at the instant it decides,
          // and this poll was replaced by an observer on that fact. The
          // delivery rate did NOT improve (14/20 against 17/20, same bench,
          // same twenty seeds), so the session is genuinely not being created
          // in those runs rather than being created and read too early. The
          // change was reverted: it moved no measure and would have cost a
          // permanent divergence in EventStateManager.cpp.
          setTimeout(() => {
            const session = this._getCurrentDragSession();
            this._browserPage.emit('pageInputEvent', { type: 'juggler-drag-finalized', dragSessionStarted: !!session });
          }, 0);
        }
      }),
      helper.addObserver(this._onWindowOpen.bind(this), 'webNavigation-createdNavigationTarget-from-js'),
      this._runtime.events.onErrorFromWorker((domWindow, message, stack, location) => {
        const frame = this._frameTree.frameForDocShell(domWindow.docShell);
        if (!frame)
          return;
        this._browserPage.emit('pageUncaughtError', {
          frameId: frame.id(),
          message,
          stack,
          location,
        });
      }),
      this._runtime.events.onConsoleMessage(msg => this._browserPage.emit('runtimeConsole', msg)),
      this._runtime.events.onRuntimeError(this._onRuntimeError.bind(this)),
      this._runtime.events.onExecutionContextCreated(this._onExecutionContextCreated.bind(this)),
      this._runtime.events.onExecutionContextDestroyed(this._onExecutionContextDestroyed.bind(this)),
      this._runtime.events.onBindingCalled(this._onBindingCalled.bind(this)),
      browserChannel.register('page', {
        // Answered at once: the answer leaves after what this end had queued (PageHandler._confirmCut, _holdLoadBehindBarrier,
        // _afterTheCommitsBelow). It says whether the frame's document has its root element, which is when it is told.
        barrier: ({frameId}) => ({documentInserted: !!this._frameTree.frame(frameId)?.domWindow()?.document?.documentElement}),
        firstPaint: this._firstPaint.bind(this),
        adoptNode: this._adoptNode.bind(this),
        getContentSecurityPolicy: this._getContentSecurityPolicy.bind(this),
        describeNode: this._describeNode.bind(this),
        frameBoxTransform: this._frameBoxTransform.bind(this),
        frameViewport: this._frameViewport.bind(this),
        elementAtom: this._elementAtom.bind(this),
        focusHere: this._focusHere.bind(this),
        dispatchKeyEvent: this._dispatchKeyEvent.bind(this),
        armLanding: this._armLanding.bind(this),
        getFrameQuads: this._getFrameQuads.bind(this),
        insertText: this._insertText.bind(this),
        scrollIntoViewIfNeeded: this._scrollIntoViewIfNeeded.bind(this),
        setFileInputFiles: this._setFileInputFiles.bind(this),
        setUserInput: this._setUserInput.bind(this),
        selectOptions: this._selectOptions.bind(this),
        effectiveZoom: this._effectiveZoom.bind(this),
        evaluate: this._runtime.evaluate.bind(this._runtime),
        callFunction: this._runtime.callFunction.bind(this._runtime),
        getObjectProperties: this._runtime.getObjectProperties.bind(this._runtime),
        disposeObject: this._runtime.disposeObject.bind(this._runtime),
      }),
    ];
  }

  // A frame as it is: attached, its committed document, its navigation in
  // flight. What the client is told of a page it attaches to.
  _reportFrame(frame) {
    this._onFrameAttached(frame);
    if (frame.url() || frame.pendingNavigationId()) {
      const known = {
        frameId: frame.id(),
        url: frame.url(),
        name: frame.name(),
        innerWindowId: frame.domWindow()?.windowGlobalChild?.innerWindowId,
        navigationId: frame.lastCommittedNavigationId() || undefined,
        pendingNavigationId: frame.pendingNavigationId() || undefined,
      };
      tracePageAgent('page-agent', 'frameKnown', known);
      this._framesChannel.emit('frameKnown', known);
    }
  }

  // Every execution context there is, after the client drops the ones it held.
  _reportExecutionContexts() {
    this._browserPage.emit('runtimeExecutionContextsCleared', {});
    for (const context of this._runtime.executionContexts()) {
      // An iframe starts in the process of its embedder and may leave it for a process of its own: the contexts
      // it made here stay in the runtime, of a window that is not the frame's any more. The process that holds the
      // frame now says its contexts; said from here as well they would replace the real ones (the mux takes the
      // last root to announce a frame's context for the frame's), and the client would evaluate in a stale window.
      const frameId = context.auxData().frameId;
      if (frameId !== undefined && !this._frameTree.frame(frameId))
        continue;
      this._onExecutionContextCreated(context);
    }
  }

  /**
   * The main frame's document came back from the back-forward cache, and its
   * navigation is committed (FrameTree.announceRestoredDocument). The client
   * dropped this page's iframes and contexts when the document that replaced
   * it committed, and they are all still here, so the page is reported as it
   * is - the iframes, the contexts it really has - and then as loaded: its
   * `DOMContentLoaded` and `load` fired the first time round and do not fire
   * again, so a caller waiting for them would wait for good.
   */
  _onDocumentRestored(mainFrame) {
    // The parent counts the restores of the page and makes the navigation of this one (started, committed).
    this._framesChannel.emit('frameDocumentRestored', {
      frameId: mainFrame.id(),
      url: mainFrame.url(),
      name: mainFrame.name(),
      innerWindowId: mainFrame.domWindow()?.windowGlobalChild?.innerWindowId,
    });
    for (const frame of this._frameTree.frames()) {
      if (frame !== mainFrame)
        this._reportFrame(frame);
    }
    this._reportExecutionContexts();
    // The contexts first, then the workers (see the constructor).
    this.leaveCache();
    this._emitAllEvents(mainFrame);
  }

  // The document of this root goes into the back-forward cache (its `pagehide` with `persisted`, said BEFORE the
  // channel detaches: what is said after waits for the restore). A worker belongs to the current document, so the
  // workers of this root end for the client now, not when the document comes back. The worker itself lives on,
  // frozen, in the cache: its WorkerData stays, and `leaveCache` says it again.
  enterCache() {
    if (this._inCache)
      return;
    this._inCache = true;
    // Before the window is frozen: the debuggers that go away from now on are the ones that come back.
    this._frameTree.enterCache();
    for (const workerId of this._workerData.keys())
      this._browserPage.emit('pageWorkerDestroyed', { workerId });
  }

  // The document of this root is the current one again (the channel is attached again, in main.js). Said once, by
  // whichever of the restore of the main document and the reattachment comes first: every root has this, the one
  // that restores a main document and the ones that do not.
  leaveCache() {
    if (!this._inCache)
      return;
    this._inCache = false;
    this._frameTree.leaveCache();
    this._reportWorkers();
  }

  _emitAllEvents(frame) {
    this._browserPage.emit('pageEventFired', {
      frameId: frame.id(),
      name: 'DOMContentLoaded',
    });
    this._browserPage.emit('pageEventFired', {
      frameId: frame.id(),
      name: 'load',
    });
  }

  _onExecutionContextCreated(executionContext) {
    this._browserPage.emit('runtimeExecutionContextCreated', {
      executionContextId: executionContext.id(),
      auxData: executionContext.auxData(),
    });
  }

  _onExecutionContextDestroyed(executionContext) {
    this._browserPage.emit('runtimeExecutionContextDestroyed', {
      executionContextId: executionContext.id(),
    });
  }

  // Every worker there is, said again after `runtimeExecutionContextsCleared` (which makes the parent forget the
  // workers of this root). A worker already followed keeps its WorkerData; it is only announced anew.
  _reportWorkers() {
    for (const worker of this._frameTree.workers()) {
      if (this._workerData.has(worker.id()))
        this._announceWorker(worker);
      else
        this._onWorkerCreated(worker);
    }
  }

  _onWorkerCreated(worker) {
    const workerData = new WorkerData(this, this._browserChannel, worker);
    this._workerData.set(worker.id(), workerData);
    // In the cache the client holds no worker of this root; `leaveCache` says every worker there is.
    if (!this._inCache)
      this._announceWorker(worker);
  }

  _announceWorker(worker) {
    this._browserPage.emit('pageWorkerCreated', {
      workerId: worker.id(),
      frameId: worker.frame().id(),
      url: worker.url(),
    });
  }

  _onWorkerDestroyed(worker) {
    const workerData = this._workerData.get(worker.id());
    if (!workerData)
      return;
    this._workerData.delete(worker.id());
    workerData.dispose();
    // Already said ended when the document went into the cache: not twice.
    if (this._inCache)
      return;
    this._browserPage.emit('pageWorkerDestroyed', {
      workerId: worker.id(),
    });
  }

  _onWindowOpen(subject) {
    if (!(subject instanceof Ci.nsIPropertyBag2))
      return;
    const props = subject.QueryInterface(Ci.nsIPropertyBag2);
    const hasUrl = props.hasKey('url');
    const createdDocShell = props.getPropertyAsInterface('createdTabDocShell', Ci.nsIDocShell);
    // The root of a fragment that is not the page's main frame does not handle a window opened for the page.
    if (!hasUrl && createdDocShell === this._docShell && this._frameTree._isPageMain(this._frameTree.mainFrame()) &&
        this._frameTree.forcePageReady())
      this._emitAllEvents(this._frameTree.mainFrame());
  }

  _linkClicked(sync, anchorElement) {
    if (anchorElement.documentGlobal.docShell !== this._docShell)
      return;
    this._browserPage.emit('pageLinkClicked', { phase: sync ? 'after' : 'before' });
  }

  _filePickerShown(inputElement) {
    const frame = this._findFrameForNode(inputElement);
    if (!frame)
      return;
    this._browserPage.emit('pageFileChooserOpened', {
      executionContextId: frame.mainExecutionContext().id(),
      element: frame.mainExecutionContext().rawValueToRemoteObject(inputElement)
    });
  }

  _findFrameForNode(node) {
    return this._frameTree.frames().find(frame => {
      const doc = frame.domWindow()?.document;
      return !!doc && (node === doc || node.ownerDocument === doc);
    });
  }

  onWindowEvent(event) {
    if (event.type !== 'DOMContentLoaded' && event.type !== 'load')
      return;
    if (!event.target.documentGlobal)
      return;
    const docShell = event.target.documentGlobal.docShell;
    const frame = this._frameTree.frameForDocShell(docShell);
    if (!frame)
      return;
    this._browserPage.emit('pageEventFired', {
      frameId: frame.id(),
      name: event.type,
    });
  }

  _onRuntimeError({ executionContext, message, stack, location }) {
    this._browserPage.emit('pageUncaughtError', {
      frameId: executionContext.auxData().frameId,
      message: message.toString(),
      stack: stack.toString(),
      location,
    });
  }

  // The load of a frame began in this process: the parent hears of it here when no request tells it (about:blank,
  // data:, a navigation the network never sees).
  _onNavigationStarted(frame) {
    const started = {
      frameId: frame.id(),
      navigationId: frame.pendingNavigationId(),
    };
    tracePageAgent('page-agent', 'frameNavigationStarted', started);
    this._framesChannel.emit('frameNavigationStarted', started);
  }

  // A document appeared in a frame of this process. The parent knows whether a navigation of the frame is in flight.
  // Every commit says which document it is of (`innerWindowId`): it can reach the parent when the parent has another.
  _onDocumentInserted(frame, navigationId) {
    const inserted = {
      frameId: frame.id(),
      navigationId,
      url: frame.url(),
      name: frame.name(),
      innerWindowId: frame.domWindow()?.windowGlobalChild?.innerWindowId,
    };
    tracePageAgent('page-agent', 'frameDocumentInserted', inserted);
    this._framesChannel.emit('frameDocumentInserted', inserted);
  }

  // The first document of a frame, which no navigation made (the about:blank a tree finds when it is born): the
  // parent has no navigation for it, so it is said as a frame that is already loaded.
  _onInitialDocumentCommitted(frame) {
    if (frame.lastCommittedNavigationId())
      return;
    const known = {
      frameId: frame.id(),
      url: frame.url(),
      name: frame.name(),
      innerWindowId: frame.domWindow()?.windowGlobalChild?.innerWindowId,
    };
    tracePageAgent('page-agent', 'frameKnown', known);
    this._framesChannel.emit('frameKnown', known);
  }

  // A navigation of this process ended in an error, or Firefox refused it before any channel reported progress. This
  // process says so because it is the one that sees the end of the load in order with the documents it inserts: a
  // navigation whose document was inserted before the load was cut (a page that navigates from its first script) has
  // committed, and is not aborted.
  //
  // `reporter`: {browsingContextId, childId}, the docShell that saw the end and this process. The parent knows from which
  // docShell it moved a navigation, and does not take for the navigation's end what that docShell says of it afterwards.
  _onNavigationAborted(frame, navigationId, errorText, reporter) {
    const aborted = {
      frameId: frame.id(),
      navigationId,
      errorText,
      reporter,
    };
    tracePageAgent('page-agent', 'frameNavigationAborted', aborted);
    this._framesChannel.emit('frameNavigationAborted', aborted);
  }

  _onSameDocumentNavigation(frame) {
    this._browserPage.emit('pageSameDocumentNavigation', {
      frameId: frame.id(),
      url: frame.url(),
    });
  }

  // The root of a fragment that is not the page's main frame (a frame whose parent is in another process) is
  // announced by the parent (FrameLifecycle) with the right parent: said from here too, the client would see a
  // second frame with no parent.
  _isFragmentRootOfAnotherProcess(frame) {
    return frame === this._frameTree.mainFrame() && !this._frameTree._isPageMain(frame);
  }

  _onFrameAttached(frame) {
    if (this._isFragmentRootOfAnotherProcess(frame))
      return;
    this._browserPage.emit('pageFrameAttached', {
      frameId: frame.id(),
      parentFrameId: frame.parentFrame() ? frame.parentFrame().id() : undefined,
    });
    if (frame.parentFrame())
      this._watchFrameName(frame.id(), frame.domWindow()?.frameElement);
  }

  // The name (name, else id) of the <iframe> of a child frame, said when the frame attaches and at every change of
  // either attribute. The attributes of the element exist only in this process: a child that leaves it for a process
  // of its own cannot say them. The changes are heard by Gecko's own observer (juggler/framename): one of script
  // queues a microtask, and a page that changes the attribute reads the order of its microtasks.
  _watchFrameName(frameId, element) {
    const browsingContextId = element?.browsingContext.id;
    if (!element || this._namedFrames.has(browsingContextId))
      return;
    this._namedFrames.add(browsingContextId);
    frameNames.watch(element);
  }

  // Said beside the channel, not on it: the channel keeps what it says until the parent has answered, a script that
  // keeps this process busy keeps the answer unread, and the child, in a process of its own, commits meanwhile.
  _onFrameName(browsingContext, topic, name) {
    if (this._namedFrames.has(browsingContext.id))
      this._browserChannel.sendBesideTheChannel('juggler:frame-name', {browsingContextId: browsingContext.id, name});
  }

  _onFrameDetached(frame) {
    // The frames of a page come and go: a detached one is not kept.
    this._namedFrames.delete(frame._browsingContext.id);
    if (this._isFragmentRootOfAnotherProcess(frame))
      return;
    this._browserPage.emit('pageFrameDetached', {
      frameId: frame.id(),
    });
  }

  _onBindingCalled({executionContextId, name, payload}) {
    this._browserPage.emit('pageBindingCalled', {
      executionContextId,
      name,
      payload
    });
  }

  dispose() {
    try {
      for (const workerData of this._workerData.values()) {
        try {
          workerData.dispose();
        } catch (e) {
          if (e) dump(`[PageAgent] dispose of a worker's data failed: ${e.message}\n`);
        }
      }
    } finally {
      this._workerData.clear();
      this._armedLandings.clear();
      this._namedFrames.clear();
      this._framesChannel.dispose();
      helper.removeListeners(this._eventListeners);
    }
  }

  // Answers 'painted' once the document of the page is no longer painting-suppressed, which is when the parent drops
  // the paint of the previous one: DidUnsuppressPainting left this process before this answer does.
  async _firstPaint() {
    const win = this._frameTree.mainFrame().domWindow();
    const utils = win.windowUtils;
    if (!utils.paintingSuppressed)
      return 'painted';
    if (win.document.readyState !== 'complete' || win.document.hidden)
      return 'unpainted';
    const target = win.docShell.chromeEventHandler;
    return await new Promise(resolve => {
      const end = answer => {
        target.removeEventListener('MozAfterPaint', onPaint);
        win.removeEventListener('pagehide', onHide);
        resolve(answer);
      };
      const onPaint = () => {
        if (!utils.paintingSuppressed)
          end('painted');
      };
      const onHide = () => end('unpainted');
      target.addEventListener('MozAfterPaint', onPaint);
      win.addEventListener('pagehide', onHide);
    });
  }

  async _adoptNode({frameId, objectId, executionContextId}) {
    let unsafeObject;
    if (!objectId) {
      // The <iframe> of a frame, asked in the process of its parent (ContentMux routes it by the
      // execution context). The child may be in another process: it has no Frame here, only a browsing
      // context, and the browsing context knows its embedder element.
      const browsingContext = this._frameTree.browsingContextOf(frameId);
      if (!browsingContext)
        throw new Error('Failed to find frame with id = ' + frameId);
      unsafeObject = browsingContext.embedderElement;
      if (!unsafeObject)
        throw new Error('Frame has been detached');
    } else {
      const frame = this._frameTree.frame(frameId);
      if (!frame)
        throw new Error('Failed to find frame with id = ' + frameId);
      unsafeObject = frame.unsafeObject(objectId);
    }
    const context = this._runtime.findExecutionContext(executionContextId);
    const fromPrincipal = unsafeObject.nodePrincipal;
    const toFrame = this._frameTree.frame(context.auxData().frameId);
    const toPrincipal = toFrame.domWindow().document.nodePrincipal;
    if (!toPrincipal.subsumes(fromPrincipal))
      return { remoteObject: null };
    return { remoteObject: context.rawValueToRemoteObject(unsafeObject) };
  }

  /**
   * The element behind `objectId`, as the Xray this chrome code must hold.
   *
   * Everything below calls [ChromeOnly] members (`setUserInput`,
   * `userFinishedInteracting`, `mozSetDndFilesAndDirectories`), which exist
   * only on the Xray: through a waived wrapper the call would run as the
   * page and find nothing. It is also what makes an event this file has to
   * build itself trusted - EventDispatcher marks it so because the caller is
   * chrome - so it is checked here, BEFORE anything reaches the page, rather
   * than read back from `isTrusted` after the page has already seen it.
   */
  /**
   * Marionette's own answer for an element: the Selenium atoms Firefox ships
   * with the remote agent (`atom.sys.mjs`), getVisibleText for an element's
   * text and isElementDisplayed for whether it is shown. Marionette runs
   * them in a sandbox with the Xrays waived, so a page that replaced
   * `getComputedStyle` or `getBoundingClientRect` sees every call; here the
   * same sources run through Xrays. Measured on 24 elements with both atoms
   * against Marionette's run in the same engine: 48 answers of 48 equal, and
   * the page's own functions called 0 times (1001 for Marionette's run).
   */
  _elementAtom({frameId, objectId, atom}) {
    const element = this._xrayElement(frameId, objectId);
    const win = element.documentGlobal;
    const ATOM_SOURCES = ChromeUtils.importESModule(
        'resource://gre/modules/juggler/StealthAtoms.sys.mjs').stealthAtomSources();
    const sandbox = Cu.Sandbox(win, {sandboxPrototype: win, sameZoneAs: win,
                                     wantXrays: true, wantComponents: false});
    const run = Cu.evalInSandbox('(' + ATOM_SOURCES[atom] + ')', sandbox);
    const args = Cu.cloneInto([element], sandbox, {wrapReflectors: true});
    return {result: run(args[0])};
  }

  _xrayElement(frameId, objectId) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const unsafeObject = frame.unsafeObject(objectId);
    if (!unsafeObject)
      throw new Error('Object not found for id = ' + objectId);
    const element = Cu.isXrayWrapper(unsafeObject) ? unsafeObject : Cu.unwaiveXrays(unsafeObject);
    if (!Cu.isXrayWrapper(element))
      throw new Error('Object ' + objectId + ' is not reachable through an Xray');
    return element;
  }

  /**
   * The one place this engine BUILDS an input event, for the one control
   * Firefox gives chrome no user path into (see `_setUserInput`, range).
   *
   * The init dict is what Firefox's own dispatch produces, measured with real
   * input on 151: `input` is nsContentUtils::DispatchInputEvent on a control
   * without an editor (bubbles, composed, not cancelable) and `change` is
   * DispatchTrustedEvent(CanBubble::eYes, Cancelable::eNo), so not composed: a
   * document listener must not see a `change` from inside a shadow root.
   */
  _fireAsFirefoxDoes(element, type) {
    const init = { input: { bubbles: true, composed: true }, change: { bubbles: true } }[type];
    if (!init)
      throw new Error('No native shape known for "' + type + '"');
    element.dispatchEvent(new element.documentGlobal.Event(type, init));
  }

  /**
   * Commit a value into an <input>/<textarea> through the path Firefox itself
   * takes when a USER produces that value, so that Firefox, not this file,
   * decides which events the page gets and what they look like.
   *
   * `setUserInput` is that path: the datetime box calls it when the user
   * finishes typing a date, the password manager and form autofill call it to
   * fill a field, the in-content color picker calls it on every pick. It fires
   * `beforeinput`/`input` (an InputEvent `insertReplacementText` on a text
   * control, a plain Event elsewhere) and `change` by Firefox's own rule.
   *
   * Where that path stops short of what a user produces, the gap is closed
   * per control, and each gap is a measured one:
   *  - date/time/datetime-local: `setUserInput` assumes the datetime box is
   *    the caller and does not tell it the value changed, so its fields would
   *    keep showing the old value (and a later commit from them would undo
   *    ours). It is told with the engine's own notification for any value set
   *    from outside it, `MozDateTimeValueChanged`, non-bubbling, inside the UA
   *    widget: the page cannot hear it.
   *  - color: the release build's picker is the native dialog, whose `Done`
   *    fires `change` from C++; `setUserInput` never does for a color (it is
   *    not a change-on-blur control). It is fired here, as Firefox's own
   *    in-content picker does (ColorPickerChild.closeImpl).
   *  - range: Firefox moves a range for a user only from a pointer drag or a
   *    key, both in C++, and `setUserInput` on a FOCUSED range defers `change`
   *    to blur - where a user's drag fires it at the release. Firing it here
   *    as well would make that blur fire a second one. So the value is set as
   *    a script would and both events are fired with Firefox's shape: the
   *    least distant path, and the only one built here.
   * A value equal to the current one commits nothing, as for a user: the
   * datetime box and the color dialog both stop there.
   */
  async _setUserInput({frameId, objectId, value}) {
    const element = this._xrayElement(frameId, objectId);
    const win = element.documentGlobal;
    const isInput = win.HTMLInputElement.isInstance(element);
    if (!isInput && !win.HTMLTextAreaElement.isInstance(element))
      throw new Error('Element is not an <input> or <textarea>');
    const type = element.type;
    if (isInput && !element.mozIsTextField(false) && !kUserValueTypes.has(type))
      throw new Error('Input of type "' + type + '" has no user value to set');
    if (isInput) {
      // What the control would hold: a value it sanitizes away is refused
      // before the page sees anything. Firefox's own sanitizer decides, run on
      // a detached <input> carrying the same attributes (`min`/`max`/`step`
      // move a range, `alpha`/`colorspace` decide what a color accepts). Not a
      // clone: cloning runs a customized built-in's constructor, which the
      // page sees. Not the handlers either: nothing on a probe may compile.
      const probe = element.ownerDocument.createElement('input');
      for (const name of element.getAttributeNames()) {
        if (!name.startsWith('on'))
          probe.setAttribute(name, element.getAttribute(name));
      }
      probe.value = value;
      if (probe.value !== value)
        throw new Error('Malformed value');
    }
    if (element.value === value)
      return { changed: false };
    if (type === 'range') {
      element.value = value;
      this._fireAsFirefoxDoes(element, 'input');
      this._fireAsFirefoxDoes(element, 'change');
      return { changed: true };
    }
    element.setUserInput(value);
    if (type === 'color') {
      this._fireAsFirefoxDoes(element, 'change');
    } else if (isInput && element.dateTimeBoxElement) {
      element.dateTimeBoxElement.dispatchEvent(new win.Event('MozDateTimeValueChanged'));
    }
    return { changed: true };
  }

  /**
   * Select options the way the dropdown does when a user picks one.
   *
   * SelectChild sets the selection and then calls `userFinishedInteracting`,
   * under `setHandlingUserInput`: Firefox fires `input` and `change` from there
   * (nsContentUtils::DispatchInputEvent, DispatchTrustedEvent), and marks the
   * control user-interacted for :user-valid/:user-invalid. The listbox, the
   * keyboard and the dropdown all end in that same call. Nothing is fired
   * when the selection did not change, as for a user picking the option that
   * was already selected.
   *
   * `indices` are positions in `select.options`, resolved by the caller: which
   * option a label or a value names is the caller's matching, not ours.
   */
  async _selectOptions({frameId, objectId, indices}) {
    const select = this._xrayElement(frameId, objectId);
    const win = select.documentGlobal;
    if (!win.HTMLSelectElement.isInstance(select))
      throw new Error('Element is not a <select> element');
    const options = [...select.options];
    for (const index of indices) {
      if (!Number.isInteger(index) || index < 0 || index >= options.length)
        throw new Error('No option at index ' + index);
    }
    if (!select.multiple && indices.length > 1)
      throw new Error('A single <select> takes one option, got ' + indices.length);
    const before = options.map(option => option.selected);
    if (select.multiple)
      options.forEach((option, index) => option.selected = indices.includes(index));
    else
      select.selectedIndex = indices.length ? indices[0] : -1;
    const changed = options.some((option, index) => option.selected !== before[index]);
    const handlingUserInput = win.windowUtils.setHandlingUserInput(changed);
    try {
      select.userFinishedInteracting(changed);
    } finally {
      handlingUserInput.destruct();
    }
    return { changed };
  }

  /**
   * Put files into an <input type=file> the way Firefox does when a user
   * hands them over.
   *
   * `mozSetDndFilesAndDirectories` is the drop path, and it ends in the same
   * DispatchChangeEventCallback the file picker's `Done` uses: Firefox fires
   * `input` and `change` itself and marks the control user-interacted. The
   * picker also grants user activation when it closes, so a `change` handler
   * may open a popup; that is granted here first, as `Done` does.
   *
   * ⛔ THE FILES ARE BORN IN THE PAGE'S GLOBAL, through the Xray of the page's
   * own `File`/`Directory`. The drop path keeps the objects it is given, so a
   * File made with this actor's `File` ended up in `input.files` as a chrome
   * object: the page could count it and not read it, and a `change` handler
   * touching `file.name` threw "Permission denied" - measured, every listener
   * that read the file died. `mozSetFileArray` hid this by copying each file
   * into the input's global, which the drop path does not do.
   * STEALTH-MIRROR(filepicker-done)
   * HTMLInputElement::nsFilePickerShownCallback::Done of HTMLInputElement.cpp
   * at FIREFOX_159_0_RELEASE.
   */
  async _setFileInputFiles({objectId, frameId, files}) {
    const input = this._xrayElement(frameId, objectId);
    const win = input.documentGlobal;
    if (!win.HTMLInputElement.isInstance(input) || input.type !== 'file')
      throw new Error('Element is not an <input type=file>');
    let nsFiles;
    if (input.webkitdirectory) {
      nsFiles = await new win.Directory(files[0]).getFiles(true);
    } else {
      nsFiles = await Promise.all(files.map(filePath => win.File.createFromFileName(filePath)));
    }
    input.ownerDocument.notifyUserGestureActivation();
    input.mozSetDndFilesAndDirectories(nsFiles);
  }

  /**
   * The full zoom actually in effect for this page, which is not always the
   * one requested: the device context rounds it to whole app units per device
   * pixel, so a requested 1.1 is 60/55 = 1.0909. A point in the page's CSS
   * pixels lands at that factor in the chrome window, so the parent asks for
   * this number instead of reading the requested `BrowsingContext.fullZoom`.
   */
  _effectiveZoom() {
    const viewer = this._docShell.docViewer;
    if (!viewer)
      throw new Error('The page has no document viewer to read its zoom from');
    return { zoom: viewer.deviceFullZoomForTest };
  }

  // The quads of a node in the document of the fragment root of THIS process, with the root's frame id and
  // the size of its viewport: what the parent needs to carry them across a process boundary
  // (PageHandler['Page.getContentQuads']). For the main root the fragment root is the top document: the
  // numbers are those of the page. Everything between the node and the root, however many frames of this
  // process, is one layout call, transforms included.
  _getFrameQuads({objectId, frameId}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const unsafeObject = frame.unsafeObject(objectId);
    if (!unsafeObject.getBoxQuads)
      throw new Error('RemoteObject is not a node');
    const rootFrame = this._frameTree.mainFrame();
    const win = rootFrame.domWindow();
    const quads = unsafeObject.getBoxQuads({relativeTo: win.document}).map(quad => {
      return {
        p1: {x: quad.p1.x, y: quad.p1.y},
        p2: {x: quad.p2.x, y: quad.p2.y},
        p3: {x: quad.p3.x, y: quad.p3.y},
        p4: {x: quad.p4.x, y: quad.p4.y},
      };
    });
    return {quads, rootFrameId: rootFrame.id(), viewport: {width: win.innerWidth, height: win.innerHeight}};
  }

  _getContentSecurityPolicy({frameId}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    return {policy: frame.domWindow().document.cspJSON};
  }

  _describeNode({objectId, frameId}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const unsafeObject = frame.unsafeObject(objectId);
    // The frame of an <iframe>, <object> or <embed> is the frame of the browsing context it holds. The
    // browsing context is there in every process, also when the content is in another one and has no
    // docShell here to compare.
    let contentBrowsingContext = unsafeObject.browsingContext;
    // An <iframe> nested too deep (nsFrameLoader::DepthTooGreat) has a browsing context that loads nothing, and
    // `contentWindow` is null for it (nsGenericHTMLFrameElement::GetContentWindowInternal). A frame that is in
    // another process has a window here, a WindowProxy. No window: no frame for the client to name.
    if (contentBrowsingContext && (unsafeObject.localName === 'iframe' || unsafeObject.localName === 'frame') && !unsafeObject.contentWindow)
      contentBrowsingContext = null;
    const contentFrameId = contentBrowsingContext ? helper.browsingContextToFrameId(contentBrowsingContext) : undefined;
    // The element is in the document of a frame of this process; a frame whose docShell is not here yet
    // has no window to ask.
    const ownerFrame = this._frameTree.frames().find(f => {
      const document = f.domWindow()?.document;
      return !!document && (unsafeObject === document || unsafeObject.ownerDocument === document);
    });
    return {
      contentFrameId,
      ownerFrameId: ownerFrame ? ownerFrame.id() : undefined,
    };
  }

  // The content box of the <iframe> that holds `childFrameId`, as the affine map that carries the child's
  // viewport into the CSS pixels of the fragment root of THIS process: O is where the child's origin lands,
  // Ex and Ey where its x and y axes go. Asked in the process of the embedder (ContentMux routes it by the
  // parent of the child); the child may be in another process and have no Frame here. The box comes from
  // the layout of this process, which is always current: the matrix the compositor sends to a child lags
  // after a scroll. Everything between the element and the fragment root of this process is one
  // getBoxQuads call, so only the step across a process boundary is an affine map.
  _frameBoxTransform({childFrameId}) {
    const browsingContext = this._frameTree.browsingContextOf(childFrameId);
    if (!browsingContext)
      throw new Error('Failed to find frame with id = ' + childFrameId);
    const embedder = browsingContext.embedderElement;
    if (!embedder)
      throw new Error('Frame has been detached');
    const rootFrame = this._frameTree.mainFrame();
    const [quad] = embedder.getBoxQuads({box: 'content', relativeTo: rootFrame.domWindow().document});
    // An <iframe> with no box (display: none) has no quad: the answer is empty, not an error.
    if (!quad)
      return {empty: true, parentRootFrameId: rootFrame.id()};
    return {
      O: {x: quad.p1.x, y: quad.p1.y},
      Ex: {x: quad.p2.x - quad.p1.x, y: quad.p2.y - quad.p1.y},
      Ey: {x: quad.p4.x - quad.p1.x, y: quad.p4.y - quad.p1.y},
      parentRootFrameId: rootFrame.id(),
    };
  }

  // The size of the viewport of a frame of this process, in its CSS pixels.
  _frameViewport({frameId}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const win = frame.domWindow();
    return {width: win.innerWidth, height: win.innerHeight};
  }

  async _scrollIntoViewIfNeeded({objectId, frameId, rect}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const unsafeObject = frame.unsafeObject(objectId);
    if (!unsafeObject.isConnected)
      throw new Error('Node is detached from document');
    const element = unsafeObject.nodeType === 1 ? unsafeObject : unsafeObject.parentElement;
    const box = nodeBox(unsafeObject);
    if (!element || !box)
      throw new Error('Node does not have a layout object');
    // ONLY IF NEEDED, and in every box that clips it: whether the node is in
    // full view is Gecko's own walk (juggler/scroll), which also knows the
    // containers that scroll, not only the viewports. What is in full view is
    // left where it is. The rect is in the node's own box, as upstream reads
    // it: a point to click at is a rect of size 0.
    const whole = !rect && element === unsafeObject;
    const wanted = rect ? {x: box.left + rect.x, y: box.top + rect.y, width: rect.width, height: rect.height} : box;
    scroller.scrollIntoViewIfNeeded(element, !whole, wanted.x, wanted.y, wanted.width, wanted.height);
  }

  /**
   * Run `send` in a task of its own, with no script of ours below it.
   *
   * An input event of a user reaches the page from the event loop with no script on the stack, so Gecko drains the
   * microtasks between one listener of the page and the next, and a `preventDefault()` made in one of them still stops
   * the event. A call made from the handler of a command (a message of the actor, or the continuation of a promise) is
   * inside a level of microtasks already, and no checkpoint runs until it returns: the page read that. A function
   * handed to the thread manager is called through XPCWrappedJS, which opens no such level.
   */
  _inATaskOfItsOwn(send) {
    return new Promise((resolve, reject) => {
      Services.tm.dispatchToMainThread(() => {
        try {
          send();
          resolve();
        } catch (e) {
          reject(e);
        }
      });
    });
  }

  async _dispatchKeyEvent({type, keyCode, code, key, repeat, location, text, born = 0, behind}) {
    // Stealthfox [B299] [F418]: the event is delivered at once and is BORN before a page's handler runs, as an input
    // event is born in the system: the page reads a `timeStamp` below its `performance.now()` (born and handed over in
    // one go they were equal, and a tracker that keeps only events from the past dropped them). `born` is that instant,
    // in ticks of the engine's clock, decided in the parent where the mouse's and the wheel's are (jugglerKeyBirth, 0:
    // none): nothing is computed or waited for here, and the order of the commands is that of their arrival. It is set
    // inside the text input processor (chrome only: setNextKeyBirth, taken by the next key), not by a timer: a timer
    // moves the delivery itself, and under load the page saw gaps and dwells of the timer, not of the declared timing.
    await this._inATaskOfItsOwn(() => {
      // The page is read here, at the key's birth, never when the command arrived: a key held at the gate beyond a
      // navigation (the keyup of an Enter that navigates) is for the document that is alive now, and the window, the
      // frame, the text input processor and the event made on the old ones are dead (nsITextInputProcessor then throws
      // "Could not convert JavaScript argument"). No await between this and the key: they are one task.
      const frame = this._frameTree.mainFrame();
      const tip = frame.textInputProcessor();
      // The page the key is for: its top-level browsing context. The engine keeps one order of births per page, and
      // this process cannot tell two pages of it apart by itself (setNextKeyBirth, chrome only).
      const pageId = frame.domWindow().browsingContext.top.id;
      const keyEvent = new (frame.domWindow().KeyboardEvent)("", {
        key,
        code,
        location,
        repeat,
        keyCode
      });
      // The birth is declared for the one key below; the finally takes it
      // back in every case (a throw before the key reaches the processor, an
      // unknown type), so no later key is born in the past by a birth it was
      // never given. No timer, no await.
      try {
        if (type === 'keydown') {
          if (text && text !== key) {
            tip.setNextKeyBirth(born, pageId);
            tip.commitCompositionWith(text, keyEvent);
          } else {
            const flags = 0;
            tip.setNextKeyBirth(born, pageId);
            tip.keydown(keyEvent, flags);
          }
        } else if (type === 'keyup') {
          if (text)
            throw new Error(`keyup does not support text option`);
          const flags = 0;
          if (!behind) {
            tip.setNextKeyBirth(born, pageId);
            tip.keyup(keyEvent, flags);
          } else if (MODIFIER_KEYS.has(key)) {
            // The page is no longer in front: its processor lets the modifier go, and no event is made.
            tip.keyup(keyEvent, tip.KEY_DONT_DISPATCH_MODIFIER_KEY_EVENT);
          }
        } else {
          throw new Error(`Unknown type ${type}`);
        }
      } finally {
        tip.setNextKeyBirth(0);
      }
    });
  }

  /**
   * Where the focus of this process's part of the page is: `{remote}`, the browsing context of a frame of another
   * process that has it, or `{}` once the document that has it here has the focus (PageHandler._rootForInput).
   * `{lost: true}` when that document is left first.
   */
  async _focusHere() {
    for (;;) {
      let document = this._frameTree.mainFrame().domWindow().document;
      for (;;) {
        let element = document.activeElement;
        while (element?.openOrClosedShadowRoot?.activeElement)
          element = element.openOrClosedShadowRoot.activeElement;
        const context = element?.browsingContext;
        if (!context)
          break;
        if (!element.contentDocument)
          return {remote: context.id};
        document = element.contentDocument;
      }
      if (document.hasFocus())
        return {};
      const window = document.defaultView;
      const focused = await new Promise(resolve => {
        const heard = event => {
          window.removeEventListener('focus', heard, true);
          window.removeEventListener('pagehide', heard, true);
          resolve(event.type === 'focus');
        };
        window.addEventListener('focus', heard, true);
        window.addEventListener('pagehide', heard, true);
      });
      if (!focused)
        return {lost: true};
    }
  }

  _getCurrentDragSession() {
    const frame = this._frameTree.mainFrame();
    const domWindow = frame?.domWindow();
    return domWindow ? dragService.getCurrentSession(domWindow) : undefined;
  }

  /**
   * Hold the element a pointer event is meant for, BEFORE the event is sent.
   *
   * ⛔ RESOLVED NOW, NOT WHEN THE ANSWER IS WANTED. The event's own handler may
   * take the element away - a button that hides on click, a submit that
   * navigates - and a lookup made afterwards then finds nothing, which is how
   * `Page.pointerLanded` failed: asked after the dispatch answered, it met a
   * document a form submission had already replaced ("Cannot find object").
   * Held here, the node is compared with where the event landed whatever the
   * page did next. [B230]
   */
  _armLanding({frameId, objectId}) {
    const frame = this._frameTree.frame(frameId);
    if (!frame)
      throw new Error('Failed to find frame with id = ' + frameId);
    const node = frame.unsafeObject(objectId);
    if (!node)
      throw new Error('Object not found for id = ' + objectId);
    this._pruneArmedLandings();
    const token = ++this._lastLandingToken;
    this._armedLandings.set(token, node);
    const seenOf = type => this._frameTree.pointerLanding(type)?.seen || 0;
    this._armedSeen.set(token, {mousemove: seenOf('mousemove'), mousedown: seenOf('mousedown'), mouseup: seenOf('mouseup')});
    // An armed landing that no ack ever reads (the event went to another document) does not stay for good.
    if (this._armedLandings.size > 8) {
      const oldest = this._armedLandings.keys().next().value;
      this._armedLandings.delete(oldest);
      this._armedSeen.delete(oldest);
    }
    // The process of this root: the acks of an event come from all the roots of the process that handled it.
    return { token, pid: Services.appinfo.processID };
  }

  /**
   * The armed nodes of a document that is not the current one of its window any more are let go: a navigation replaced
   * the document, and the node would keep the whole old document alive until the page closes.
   */
  _pruneArmedLandings() {
    for (const [token, node] of [...this._armedLandings]) {
      let stale = true;
      try {
        // A document that left its window (a navigation replaced it) has no `defaultView`. (Not compared with
        // `window.document`: the node and the window reach us through different wrappers, and `!==` of two views of one
        // document is true.) A document in the back-forward cache keeps its window, and its nodes.
        stale = !node.ownerDocument || !node.ownerDocument.defaultView;
      } catch (e) {
        // a dead object: stale
      }
      if (stale)
        this._armedLandings.delete(token);
    }
  }

  /**
   * One verdict per armed landing and per type FrameTree records (mousemove, mousedown, mouseup), read in
   * the process that heard the ack. The key is this root's token; the parent composes it with the root.
   */
  _landingVerdictsFor() {
    this._pruneArmedLandings();
    const verdicts = {};
    for (const token of [...this._armedSeen.keys()]) {
      if (!this._armedLandings.has(token))
        this._armedSeen.delete(token);
    }
    for (const [rootToken, node] of this._armedLandings) {
      const since = this._armedSeen.get(rootToken) || {};
      verdicts[rootToken] = {
        mousemove: this._landingOn(node, 'mousemove', since.mousemove),
        mousedown: this._landingOn(node, 'mousedown', since.mousedown),
        mouseup: this._landingOn(node, 'mouseup', since.mouseup),
      };
    }
    return verdicts;
  }

  /**
   * Did the last pointer event of `type` land on `node`?
   *
   * ⛔ THE ANSWER THAT LETS AN ACTION STOP LYING. The driver checks the hit
   * target BEFORE it acts and, deliberately, never re-reads the geometry after:
   * a read after the event cannot distinguish a miss from a hit whose target
   * moved by its own effect. What it can be told instead is where the event
   * itself landed, recorded at dispatch by `FrameTree`. A text node counts
   * through its parent; anything inside the element counts as the element,
   * which is also how the DOM `click` composes from `mousedown` and `mouseup`.
   * [B217]
   */
  _landingOn(node, type, since = 0) {
    const describe = (t) => {
      if (!t)
        return 'nothing';
      if (t.nodeType === 3)
        t = t.parentNode;
      if (!t || !t.tagName)
        return t && t.nodeName ? t.nodeName : 'nothing';
      const id = t.id ? '#' + t.id : '';
      const cls = t.classList && t.classList.length ? '.' + [...t.classList].join('.') : '';
      return t.tagName.toLowerCase() + id + cls;
    };
    const landing = this._frameTree.pointerLanding(type);
    if (!landing)
      return { type, landed: false, seen: 0, on: 'no ' + type + ' has reached the page' };
    // An ack is heard by every root of the process, so this tree may be answering an event that went to a root next to
    // it: the last pointer event of the type it holds is then an older one (the click before), and it is not the event's.
    if (landing.seen <= since)
      return { type, landed: false, seen: landing.seen,
               on: 'no ' + type + ' has reached this document since the landing was armed' };
    if (landing.document !== node.ownerDocument)
      return { type, landed: false, seen: landing.seen,
               on: 'a previous document; none has reached this one' };
    const target = landing.target;
    const t = target && target.nodeType === 3 ? target.parentNode : target;
    const landed = !!t && (t === node || node.contains(t));
    return { type, landed, seen: landing.seen, on: landed ? '' : describe(t) };
  }


  async _insertText({text, born = 0}) {
    // The text is born as a key is, with the birth the parent decided: its composition events are born with it.
    // As a key: the page is read and the text is committed in one task of its own.
    await this._inATaskOfItsOwn(() => {
      const frame = this._frameTree.mainFrame();
      const tip = frame.textInputProcessor();
      const pageId = frame.domWindow().browsingContext.top.id;
      try {
        tip.setNextKeyBirth(born, pageId);
        tip.commitCompositionWith(text);
      } finally {
        tip.setNextKeyBirth(0);
      }
    });
  }
}


// The box of a node in its frame's viewport, or null when it has no layout
// (display:none, not rendered). A text node is measured through a range.
function nodeBox(node) {
  if (node.nodeType === 1) {
    if (!node.getClientRects().length)
      return null;
    return node.getBoundingClientRect();
  }
  const range = node.ownerDocument.createRange();
  range.selectNode(node);
  if (!range.getClientRects().length)
    return null;
  return range.getBoundingClientRect();
}
