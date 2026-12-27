/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";

const {Helper} = ChromeUtils.importESModule('resource://gre/modules/juggler/Helper.js');
const {NetUtil} = ChromeUtils.importESModule('resource://gre/modules/NetUtil.sys.mjs');
const { ChannelEventSinkFactory } = ChromeUtils.importESModule("resource://gre/modules/juggler/ChannelEventSink.sys.mjs");
const { say } = ChromeUtils.importESModule('resource://gre/modules/juggler/Say.js');
const { sayWhenHeldTooLong } = ChromeUtils.importESModule('resource://gre/modules/juggler/EarlyProxyHold.js');
const { proxyInfoForChannel, answerProxyChallenge } = ChromeUtils.importESModule('resource://gre/modules/juggler/SessionRoute.js');
// A diagnostic trace, off unless the parent's environment asks for it (Trace.js). Tolerant: a file loaded
// where there is no Gecko (a node test) traces nothing. It says how each request began and ended: the line that was
// missing when a request was announced and the client never heard its end.
let traceNetwork = () => {};
try {
  const traceNetworkModule = ChromeUtils.importESModule('resource://gre/modules/juggler/Trace.js');
  if (traceNetworkModule && typeof traceNetworkModule.trace === 'function')
    traceNetwork = (...args) => { try { traceNetworkModule.trace(...args); } catch (e) {} };
} catch (e) {}


const Cc = Components.classes;
const Ci = Components.interfaces;
const Cu = Components.utils;
const Cr = Components.results;
const Cm = Components.manager;
const helper = new Helper();

// Cap response storage with 100Mb per tracked tab.
const MAX_RESPONSE_STORAGE_SIZE = 100 * 1024 * 1024;
// A response whose body was dropped stays as a small marker, so that Network.getResponseBody says "evicted" and
// not "not found"; the markers of a tab are capped by number.
const MAX_RESPONSE_STORAGE_ENTRIES = 2000;
const MAX_NAVIGATION_STARTS = 100;

const pageNetworkSymbol = Symbol('PageNetwork');

// Stealthfox 2026-12-11: the bodies of the responses live on disk, not in the JS heap of the parent process. A page
// held up to 100 MiB of them (MAX_RESPONSE_STORAGE_SIZE) as strings; now it holds one small entry per response and the
// bytes are in `<local profile dir>/juggler-bodies/<page id>/<request id>`, outside cache2 and storage/ (the quota
// manager and the HTTP cache never see them). The caps, the evictions and the markers are those they always were.
const BODIES_DIR_NAME = 'juggler-bodies';

function bodiesRoot() {
  return PathUtils.join(PathUtils.localProfileDir, BODIES_DIR_NAME);
}

// Stealthfox 2026-12-13: the service that writes the bodies (juggler/bodytee). The JS of the parent process does not copy a chunk: the
// channel's own stream goes to Mozilla's stream listener tee, which writes the copy on one serial queue of the engine. A build without the
// service has no copy: every body is then answered as evicted, as one that was lost, and the bytes still reach the page.
let bodyTee;

function bodyTeeService() {
  if (bodyTee === undefined) {
    try {
      const factory = Cc['@mozilla.org/juggler/body-tee;1'];
      bodyTee = factory ? factory.getService(Ci.nsIJugglerBodyTee) : null;
    } catch (e) {
      bodyTee = null;
    }
  }
  return bodyTee;
}

// A removal that never fails the caller: the files are the store of what the client may ask for, not a result. It goes through the
// queue of the writes, so that every write that comes after it is after it by the order of the queue (the cleanup of the start, the
// folder of a page that closed), never by a time.
function removeDirectory(path) {
  try {
    const service = bodyTeeService();
    if (service)
      return service.removeFolder(path).catch(() => {});
    return IOUtils.remove(path, {recursive: true, ignoreAbsent: true}).catch(() => {});
  } catch (e) {
    return Promise.resolve();
  }
}

// The file of one response body: the wrapper of its copy (nsIJugglerBodyCopy). Its `listener` is the tee the chunks of the channel go
// to, and the bytes go on to `originalListener` with the stream the channel gave. Nothing here is ever awaited by the delivery of the
// bytes to the page.
class BodyFile {
  // `owner` is the set of the page's files that are not removed yet (PageNetwork._bodyFiles): the folder of the
  // page is removed once the last of them has settled. Throws when there is no service to write the copy.
  constructor(directory, name, owner, originalListener) {
    this.directory = directory;
    this.path = PathUtils.join(directory, name);
    const service = bodyTeeService();
    if (!service)
      throw new Error('There is no service to copy the body of a response');
    this._copy = service.open(this.path, originalListener);
    this.listener = this._copy.listener;
    this._finished = null;
    this._gone = null;
    this._removed = false;
    this._reads = new Set();
    this._owner = owner;
    owner?.add(this);
  }

  // Said before a chunk goes to `listener`, and asked after it: whether the chunk reached the listener of the channel through the tee.
  // A tee that fails before it (Mozilla's nsStreamListenerTee makes the tee of the stream first) leaves the chunk undelivered.
  startChunk() {
    this._copy.startChunk();
  }

  get reached() {
    return this._copy.reached;
  }

  // The last byte came: the promise of whether every byte is on disk (false: a write failed, or the copy was given up). It settles
  // on the queue, after the writes before it and the close of the file. Said once, the same promise after that.
  finish() {
    // No chunk comes after the last: the tee, and the listener of the channel behind it, are let go with it.
    this.listener = null;
    if (!this._finished) {
      try {
        this._finished = this._copy.finish().then(written => written === true, () => false);
      } catch (e) {
        // A copy that cannot say it is finished is a copy that was lost: the body is answered as evicted, the request still ends.
        this._finished = Promise.resolve(false);
      }
    }
    return this._finished;
  }

  // The file once the writes of the copy are done, or gone: what the folder of the page waits for before it is removed.
  get ready() {
    return this._gone || this._finished || Promise.resolve();
  }

  // The bytes, after the last write. A read under way holds the removal back.
  read() {
    const read = this.finish().then(written => {
      if (!written)
        throw new Error('The body of the response could not be written to disk');
      return IOUtils.read(this.path);
    });
    const tracked = read.catch(() => {}).then(() => this._reads.delete(tracked));
    this._reads.add(tracked);
    return read;
  }

  // No byte is written from here, and the file goes once the reads under way are done (the queue deletes it after the writes it
  // has already). Said once.
  remove() {
    if (this._removed)
      return;
    this._removed = true;
    this.listener = null;
    const giveUp = () => {
      try {
        return this._copy.giveUp();
      } catch (e) {
        return undefined;
      }
    };
    this._gone = (this._reads.size ? Promise.all([...this._reads]).then(giveUp) : Promise.resolve(giveUp()))
        .catch(() => {})
        .then(() => this._owner?.delete(this));
  }
}

// The bytes of a file as the binary string they always were (one char per byte).
function toBinaryString(bytes) {
  const parts = [];
  for (let at = 0; at < bytes.length; at += 32768)
    parts.push(String.fromCharCode.apply(null, bytes.subarray(at, at + 32768)));
  return parts.join('');
}

// What tells a channel once the request that followed it holds no channel (NetworkRequest._ended): its id, or that it has
// none. Only an HTTP channel has an id, and the one channel that is not HTTP a request's listener is ever on is the one a
// redirect of it arrives on (NetworkObserver._onRedirect). `instanceof` asks the engine's object for the interface: the
// object a notification brings knows `channelId` only after it.
const NOT_HTTP = Symbol('a channel that is not HTTP');
function channelIdOrNotHttp(channel) {
  return channel instanceof Ci.nsIHttpChannel ? channel.channelId : NOT_HTTP;
}

export class PageNetwork {
  static forPageTarget(target) {
    if (!target)
      return undefined;
    let result = target[pageNetworkSymbol];
    if (!result) {
      result = new PageNetwork(target);
      target[pageNetworkSymbol] = result;
      // The page owns the teardown of what is registered on it: `PageTarget.dispose` runs its `_eventListeners`
      // through `helper.removeListeners`, and this closure is one of them.
      target._eventListeners.push(() => result.dispose());
    }
    return result;
  }

  constructor(target) {
    helper.decorateAsEventEmitter(this);
    this._target = target;
    // The requests of this page that have not ended (a request adds itself when it gets its page and leaves in `_ended`).
    this._requests = new Set();
    this._extraHTTPHeaders = null;
    // Stealthfox 2026-08-30: put back. It costs memory - up to 100 MB per tab,
    // 10 MB per single response, with eviction - and these are the limits of upstream,
    // not invented here. The price is paid because without this
    // response.text() is refused, and the traces and the HARs come out with empty bodies
    // without telling anyone.
    this._responseStorage = new ResponseStorage(MAX_RESPONSE_STORAGE_SIZE, MAX_RESPONSE_STORAGE_SIZE / 10);
    // Stealthfox 2026-12-11: the files of this page's bodies that are not removed yet (BodyFile).
    this._bodyFiles = new Set();
    this._bodiesWritten = false;
    this._requestInterceptionEnabled = false;
    // This is requestId => NetworkRequest map, only contains requests that are
    // awaiting interception action (abort, resume, fulfill) over the protocol.
    this._interceptedRequests = new Map();
  }

  setExtraHTTPHeaders(headers) {
    this._extraHTTPHeaders = headers;
  }

  // The main frame committed a navigation: the bodies of the documents it left are not readable any more, as in
  // Chromium (InspectorNetworkAgent::DidCommitLoad clears every loader but the one that committed). Without it a
  // tab keeps up to MAX_RESPONSE_STORAGE_SIZE of bodies of pages nobody can ask about.
  onMainFrameNavigationCommitted(navigationId) {
    this._responseStorage?.evictBeforeNavigation(navigationId);
  }

  // Stealthfox 2026-12-11: a promise, the bytes are read from the file (Network.getResponseBody awaits it).
  getResponseBody(requestId) {
    if (!this._responseStorage)
      throw new Error('Responses are not tracked for the given browser');
    return this._responseStorage.getBase64EncodedResponse(requestId);
  }

  // The folder of the bodies of this page: one per page, inside the root Juggler cleans at its start and at quit.
  _bodiesDirectory() {
    return PathUtils.join(bodiesRoot(), this._target.id());
  }

  combinedExtraHTTPHeaders() {
    return [
      ...(this._target.browserContext().extraHTTPHeaders || []),
      ...(this._extraHTTPHeaders || []),
    ];
  }

  enableRequestInterception() {
    this._requestInterceptionEnabled = true;
  }

  // The answer always means interception is off and nothing is held: every
  // held request is let go on its own, and one whose channel can no longer be
  // resumed (the page or the network dropped it meanwhile) neither fails the
  // command nor keeps the others held.
  disableRequestInterception() {
    this._requestInterceptionEnabled = false;
    const held = [...this._interceptedRequests.values()];
    this._interceptedRequests.clear();
    for (const intercepted of held) {
      try {
        intercepted.resume();
      } catch (e) {
        intercepted._interceptedChannel = undefined;
      }
    }
  }

  resumeInterceptedRequest(requestId, url, method, headers, postData) {
    // A URL that does not parse, or of another protocol, is refused, as the stock client refuses it, before the request is
    // taken: it stays held for another answer. The channel made for a non-HTTP URL has no request headers, and writing them kills the process
    // (InterceptedHttpChannel::ResetInterception).
    const held = this._interceptedRequests.get(requestId);
    if (url && held) {
      let scheme;
      try {
        scheme = Services.io.newURI(url).scheme;
      } catch (e) {
        throw new Error('Invalid URL');
      }
      if (scheme !== held.httpChannel.URI.scheme)
        throw new Error('New URL must have same protocol as overridden URL');
    }
    this._takeIntercepted(requestId).resume(url, method, headers, postData);
  }

  fulfillInterceptedRequest(requestId, status, statusText, headers, base64body) {
    this._takeIntercepted(requestId).fulfill(status, statusText, headers, base64body);
  }

  abortInterceptedRequest(requestId, errorCode) {
    this._takeIntercepted(requestId).abort(errorCode);
  }

  _takeIntercepted(requestId) {
    const intercepted = this._interceptedRequests.get(requestId);
    if (!intercepted)
      throw new Error(`Cannot find request "${requestId}"`);
    this._interceptedRequests.delete(requestId);
    return intercepted;
  }

  // The page target is disposed: nothing of this page's network is kept. Every request that did not end ends (through the
  // end every request has, which also takes it out of `_requests`, the held map and the observer's maps), the stored
  // bodies go, and the target no longer carries this object.
  dispose() {
    for (const request of [...this._requests])
      request._endWithItsPage();
    this._responseStorage.dispose();
    if (this._target[pageNetworkSymbol] === this)
      delete this._target[pageNetworkSymbol];
    // Stealthfox 2026-12-11: the folder of the page goes once the writes in flight have settled (a write that lands
    // after the removal of its folder would leave a file nobody owns until the next start).
    if (this._bodiesWritten) {
      const files = [...this._bodyFiles];
      this._bodyFiles.clear();
      Promise.allSettled(files.map(file => file.ready)).then(() => {
        try {
          return removeDirectory(this._bodiesDirectory());
        } catch (e) {
          return undefined;
        }
      });
    }
  }
}

// The identifier of the load a document request belongs to: a property the parent writes on the channel of the load
// (StealthSetLoadIdentifier, docshell/base/StealthNavigationEvents.h) and every replacement of the channel copies.
// A document channel that was not opened by DocumentLoadListener has none and reports 0.
function loadIdentifierOf(httpChannel) {
  const properties = httpChannel.QueryInterface(Ci.nsIPropertyBag2);
  return properties.hasKey('juggler.loadIdentifier') ? properties.getPropertyAsACString('juggler.loadIdentifier') : '0';
}

class NetworkRequest {
  constructor(networkObserver, httpChannel, redirectedFrom) {
    this._networkObserver = networkObserver;
    this.httpChannel = httpChannel;

    const loadInfo = this.httpChannel.loadInfo;
    // A request the parent makes for a page (a fetch with keepalive, which FetchService runs in the parent process) has no
    // browsingContext in its loadInfo: Gecko names the page in `associatedBrowsingContext`. Without it the request belonged to
    // no page, and the client heard no `request` event for it (stock Playwright's Firefox reports it).
    const browsingContext = loadInfo?.frameBrowsingContext || loadInfo?.workerAssociatedBrowsingContext || loadInfo?.associatedBrowsingContext || loadInfo?.browsingContext;

    this._frameId = helper.browsingContextToFrameId(browsingContext);

    this.requestId = httpChannel.channelId + '';
    this.navigationId = httpChannel.isMainDocumentChannel && loadInfo ? helper.toProtocolNavigationId(loadIdentifierOf(httpChannel)) : undefined;

    // Stealthfox 2026-08-30: put back with the reading of the bodies. Stealthfox 2026-12-11: no chunk is kept here:
    // the bytes go to the file of the request (BodyFile, made at its first chunk), and only the length is counted.
    this._responseBodySize = 0;
    this._bodyFile = null;
    // The file was given up (the response passed the cap, or the request ended without storing its body): no byte
    // after that is written.
    this._bodyGivenUp = false;
    this._bodyLost = false;
    // Set by NetworkObserver._onServiceWorkerResponse when a service worker
    // answered this request; read once, when the response is reported.
    this._fulfilledByServiceWorker = false;

    this._redirectedIndex = 0;
    // The request a redirect continues is ended just below, and an ended request holds no page: what is wanted of it is read first.
    const redirectedFromPageNetwork = redirectedFrom?._pageNetwork;
    if (redirectedFrom) {
      this.redirectedFromId = redirectedFrom.requestId;
      this._redirectedIndex = redirectedFrom._redirectedIndex + 1;
      this.requestId = this.requestId + '-redirect' + this._redirectedIndex;
      this.navigationId = redirectedFrom.navigationId;
      // Finish previous request now. Since we inherit the listener, we could in theory
      // use onStopRequest, but that will only happen after the last redirect has finished.
      redirectedFrom._sendOnRequestFinished(true);
      // The channel the redirect arrives on is adopted (this request listens to it): the old request has nothing to follow.
      redirectedFrom._hopChannel = undefined;
    }
    // In case of proxy auth, we get two requests with the same channel:
    // - one is pre-auth
    // - second is with auth header.
    //
    // In this case, we create this NetworkRequest object with a `redirectedFrom`
    // object, and they both share the same httpChannel.
    //
    // Since we want to maintain _channelToRequest map without clashes,
    // we must call `_sendOnRequestFinished` **before** we update it with a new object
    // here.
    if (this._networkObserver._channelToRequest.has(this.httpChannel))
      throw new Error(`Internal Error: invariant is broken for _channelToRequest map`);
    this._networkObserver._channelToRequest.set(this.httpChannel, this);

    if (redirectedFrom) {
      this._pageNetwork = redirectedFromPageNetwork;
    } else if (browsingContext) {
      const target = this._networkObserver._targetRegistry.targetForBrowserId(browsingContext.browserId);
      this._pageNetwork = PageNetwork.forPageTarget(target);
    }
    if (this._pageNetwork)
      (this._pageNetwork._requests ||= new Set()).add(this);
    // Kept as a number: the request is asked about service workers after its channel was let go (see `_ended`).
    this._userContextId = loadInfo?.originAttributes?.userContextId;
    this._shouldYieldInterceptionToServiceWorker = false;
    this._expectingResumedRequest = undefined;  // { method, headers, postData }
    this._overriddenHeadersForRedirect = redirectedFrom?._overriddenHeadersForRedirect;
    this._sentOnRequest = false;
    this._sentOnResponse = false;
    this._fulfilled = false;
    // The end of a request is told once (`_end`), and only for a request whose start the client was told (`_startUnsaid`
    // goes down when it is).
    this._startUnsaid = true;
    this._endSaid = false;
    // The channel a redirect of this request arrives on, until it is adopted by the request that follows (`redirectedFrom`),
    // HTTP or not: if it dies first, or is not HTTP, what it says reaches this request, the listener it inherited.
    this._hopChannel = undefined;
    // An internal redirect replaced the channel and the replacement has not reached http-on-modify-request yet (when it
    // is a resume of ours, `_expectingResumedRequest` says so).
    this._replacementPending = false;

    if (this._overriddenHeadersForRedirect)
      overrideRequestHeaders(httpChannel, this._overriddenHeadersForRedirect);
    else if (this._pageNetwork)
      appendExtraHTTPHeaders(httpChannel, this._pageNetwork.combinedExtraHTTPHeaders());

    httpChannel.QueryInterface(Ci.nsITraceableChannel);
    this._originalListener = httpChannel.setNewListener(this);
    if (redirectedFrom) {
      // Listener is inherited for regular redirects, so we'd like to avoid
      // calling into previous NetworkRequest.
      this._originalListener = redirectedFrom._originalListener;
    }
    // The request this one continues: its callbacks are still behind the callbacks of this channel (a redirect hands them on,
    // and whoever wraps them on the way, a CORS check for one, asks them), so it is let go with this one (`_letGoOfTheChain`).
    this._followed = redirectedFrom;

    this._previousCallbacks = httpChannel.notificationCallbacks;
    httpChannel.notificationCallbacks = this;

    this.QueryInterface = ChromeUtils.generateQI([
      Ci.nsIAuthPrompt2,
      Ci.nsIAuthPromptProvider,
      Ci.nsIInterfaceRequestor,
      Ci.nsINetworkInterceptController,
      Ci.nsIStreamListener,
    ]);

    if (this.redirectedFromId) {
      // Redirects are not interceptable.
      this._sendOnRequest(false);
    }
  }

  // Public interception API.
  resume(url, method, headers, postData) {
    this._expectingResumedRequest = { method, headers, postData };
    const newUri = url ? Services.io.newURI(url) : null;
    this._interceptedChannel.resetInterceptionWithURI(newUri);
    this._interceptedChannel = undefined;
  }

  // Public interception API.
  abort(errorCode) {
    const error = errorMap[errorCode] || Cr.NS_ERROR_FAILURE;
    this._interceptedChannel.cancelInterception(error);
    this._interceptedChannel = undefined;
  }

  // Public interception API.
  fulfill(status, statusText, headers, base64body) {
    this._fulfilled = true;
    this._interceptedChannel.synthesizeStatus(status, statusText);
    for (const header of headers) {
      this._interceptedChannel.synthesizeHeader(header.name, header.value);
      if (header.name.toLowerCase() === 'set-cookie') {
        Services.cookies.QueryInterface(Ci.nsICookieService);
        for (const cookieString of header.value.split('\n'))
          Services.cookies.setCookieStringFromHttp(this.httpChannel.URI, cookieString, this.httpChannel);
      }
    }
    const synthesized = Cc["@mozilla.org/io/string-input-stream;1"].createInstance(Ci.nsIStringInputStream);
    if (base64body)
      synthesized.setByteStringData(atob(base64body));
    this._interceptedChannel.startSynthesizedResponse(synthesized, null, null, '', false);
    this._interceptedChannel.finishSynthesizedResponse();
    this._interceptedChannel = undefined;
  }

  // Instrumentation called by NetworkObserver.
  _onInternalRedirect(newChannel) {
    // Intercepted requests produce "internal redirects" - this is both for our own
    // interception and service workers.
    // An internal redirect does not necessarily have the same channelId,
    // but inherits notificationCallbacks and the listener,
    // and should be used instead of an old channel.
    this._networkObserver._channelToRequest.delete(this.httpChannel);
    this._replacedChannel = this.httpChannel;
    this.httpChannel = newChannel;
    this._networkObserver._channelToRequest.set(this.httpChannel, this);
    if (!this._expectingResumedRequest)
      this._replacementPending = true;
  }

  // Instrumentation called by NetworkObserver.
  _onInternalRedirectReady() {
    // The replacement started: the channel it replaced is not the one to wait for any more.
    this._replacementPending = false;
    // Resumed request is first internally redirected to a new request,
    // and then the new request is ready to be updated.
    if (!this._expectingResumedRequest)
      return;
    const { method, headers, postData } = this._expectingResumedRequest;
    this._overriddenHeadersForRedirect = headers;
    this._expectingResumedRequest = undefined;

    if (headers)
      overrideRequestHeaders(this.httpChannel, headers);
    else if (this._pageNetwork)
      appendExtraHTTPHeaders(this.httpChannel, this._pageNetwork.combinedExtraHTTPHeaders());
    if (method)
      this.httpChannel.requestMethod = method;
    if (postData !== undefined)
      setPostData(this.httpChannel, postData, headers);
    // Last, after everything above has set what it sets: this channel is a
    // replacement built by two internal redirects, and its headers are in the
    // order Gecko rebuilt them, not the order the request had.
    if (this._wireHeaderOrder)
      restoreRequestHeaderOrder(this.httpChannel, this._wireHeaderOrder);
  }

  // nsIInterfaceRequestor
  getInterface(iid) {
    if (iid.equals(Ci.nsIAuthPrompt2) || iid.equals(Ci.nsIAuthPromptProvider)) {
      // A channel that has a page is answered by us, as it always was. A channel that has none (the captive portal check, a
      // request of the browser itself) is offered the window only where the callbacks Juggler replaced, or the load group of
      // the channel, would have offered one: where nobody offers a window the 407 stays the answer, as in the retail. Offering
      // it anyway made Gecko read the refusal of the page-less answer as a person closing the window of the proxy.
      if (!this._pageNetwork && !this._aWindowWouldBeOffered())
        throw Cr.NS_ERROR_NO_INTERFACE;
      return this;
    }
    if (iid.equals(Ci.nsINetworkInterceptController))
      return this;
    if (iid.equals(Ci.nsIAuthPrompt))  // Block nsIAuthPrompt - we want nsIAuthPrompt2 to be used instead.
      throw Cr.NS_ERROR_NO_INTERFACE;
    if (this._previousCallbacks)
      return this._previousCallbacks.getInterface(iid);
    throw Cr.NS_ERROR_NO_INTERFACE;
  }

  // nsIAuthPromptProvider
  getAuthPrompt(aPromptReason, iid) {
    return this;
  }

  // nsIAuthPrompt2
  asyncPromptAuth(aChannel, aCallback, aContext, level, authInfo) {
    let canceled = false;
    Promise.resolve().then(() => {
      if (canceled)
        return;
      const hasAuth = this.promptAuth(aChannel, level, authInfo);
      if (hasAuth)
        aCallback.onAuthAvailable(aContext, authInfo);
      else
        aCallback.onAuthCancelled(aContext, true);
    });
    return {
      QueryInterface: ChromeUtils.generateQI([Ci.nsICancelable]),
      cancel: () => {
        aCallback.onAuthCancelled(aContext, false);
        canceled = true;
      }
    };
  }

  // Whether the callbacks this request replaced, or the load group of its channel, offer a way to ask a person for credentials:
  // the three things nsHttpChannelAuthProvider asks them for (nsHttpChannelAuthProvider.cpp, PromptForIdentity and GetAuthPrompt).
  _aWindowWouldBeOffered() {
    const offers = callbacks => {
      if (!callbacks)
        return false;
      for (const iid of [Ci.nsIAuthPromptProvider, Ci.nsIAuthPrompt2, Ci.nsIAuthPrompt]) {
        try {
          if (callbacks.getInterface(iid))
            return true;
        } catch (e) {}
      }
      return false;
    };
    return offers(this._previousCallbacks) || offers(this.httpChannel?.loadGroup?.notificationCallbacks);
  }

  // nsIAuthPrompt2
  promptAuth(aChannel, level, authInfo) {
    if (authInfo.flags & Ci.nsIAuthInformation.PREVIOUS_FAILED)
      return false;
    let credentials = null;
    if (authInfo.flags & Ci.nsIAuthInformation.AUTH_PROXY) {
      // The credentials of the proxy are the record's the request leaves by (the browser's proxy for context 0), whether the
      // request has a page or not: the challenge of a proxy is not about a page. One rule, the same as the pingsender's
      // (SessionRoute.answerProxyChallenge).
      if (!answerProxyChallenge(this._networkObserver._targetRegistry.getProxyInfo(aChannel), authInfo))
        return false;
    } else {
      const pageNetwork = this._pageNetwork;
      if (!pageNetwork)
        return false;
      credentials = pageNetwork._target.browserContext().httpCredentials;
      if (!credentials)
        return false;
      const origin = aChannel.URI.scheme + '://' + aChannel.URI.hostPort;
      if (credentials.origin && origin.toLowerCase() !== credentials.origin.toLowerCase())
        return false;
      authInfo.username = credentials.username;
      authInfo.password = credentials.password;
    }
    // This will produce a new request with respective auth header set.
    // It will have the same id as ours. We expect it to arrive as new request and
    // will treat it as our own redirect.
    this._networkObserver._expectRedirect(this.httpChannel.channelId + '', this);
    return true;
  }

  // nsINetworkInterceptController
  shouldPrepareForIntercept(aURI, channel) {
    const interceptController = this._fallThroughInterceptController();
    if (interceptController && interceptController.shouldPrepareForIntercept(aURI, channel)) {
      // We assume that interceptController is a service worker if there is one,
      // and yield interception to it.
      this._shouldYieldInterceptionToServiceWorker = true;
      return true;
    }

    if (channel !== this.httpChannel) {
      // Not our channel? Just in case this happens, don't do anything.
      return false;
    }

    const shouldIntercept = this._shouldIntercept();
    if (!shouldIntercept) {
      // We are not intercepting - ready to issue onRequest.
      this._sendOnRequest(false);
      return false;
    }

    // ⛔ THE ORDER THE REQUEST WOULD HAVE GONE OUT IN, taken here because this
    // is the last moment it exists. Interception swaps this channel for an
    // InterceptedHttpChannel and resuming swaps that for a new nsHttpChannel;
    // each swap re-creates the standard headers first, copies the rest after
    // them minus Connection, Cookie and Content-Length, and adds those back
    // later at the end. Measured on HTTP/1.1 with route.continue_(): Connection
    // and Cookie after the Sec-Fetch-* group, and on a POST Referer after
    // Content-Length - an order this browser never sends without a route.
    // Only for our own interception: a service worker that lets a request
    // through resets it the same way in a stock Firefox, so that order is real.
    this._wireHeaderOrder = requestHeaders(channel);
    return true;
  }

  // nsINetworkInterceptController
  channelIntercepted(intercepted) {
    // Yield to a service worker if determined so in shouldPrepareForIntercept().
    const serviceWorker = this._shouldYieldInterceptionToServiceWorker ? this._fallThroughInterceptController() : undefined;
    // Clear the flag to avoid an infinite loop. After service worker, we should intercept ourselves.
    this._shouldYieldInterceptionToServiceWorker = false;

    if (serviceWorker) {
      const interceptedChannel = intercepted.QueryInterface(Ci.nsIInterceptedChannel);
      // If service worker will not actually intercept the request, we want to be called again.
      interceptedChannel.interceptAfterServiceWorkerResets();
      serviceWorker.channelIntercepted(intercepted);
      return;
    }

    this._interceptedChannel = intercepted.QueryInterface(Ci.nsIInterceptedChannel);

    const pageNetwork = this._pageNetwork;
    if (!pageNetwork) {
      // Just in case we disabled instrumentation while intercepting, resume and forget.
      this.resume();
      return;
    }

    // Ok, so now we have intercepted the request, let's issue onRequest.
    // If interception has been disabled while we were intercepting, resume and forget.
    const interceptionEnabled = this._shouldIntercept();
    this._sendOnRequest(!!interceptionEnabled);
    if (interceptionEnabled)
      pageNetwork._interceptedRequests.set(this.requestId, this);
    else
      this.resume();
  }

  // The channel `aRequest` is, for this request: the one it follows (`current`), the one an internal redirect replaced
  // (`replaced`), the one a redirect of it arrives on and nobody adopted yet (`hop`), or none of them (`foreign`: a
  // webcompat shim redirects to a SimpleChannel, see https://github.com/microsoft/playwright/issues/9418#issuecomment-944836244).
  _whichChannel(aRequest) {
    // A request that ended holds no channel (see `_ended`): its channels are told apart by their ids, as before the end, so that
    // the channel that is still running goes on reaching the chain it owns (a page that goes while a redirect to an add-on's
    // resource is under way: that channel's start still reaches the listener that refuses it, see below), and one that is
    // none of ours is still dropped.
    if (this._channelIdsAtEnd) {
      const id = aRequest ? channelIdOrNotHttp(aRequest) : undefined;
      for (const [which, known] of Object.entries(this._channelIdsAtEnd)) {
        if (id !== undefined && id === known)
          return which;
      }
      return 'foreign';
    }
    if (aRequest === this.httpChannel)
      return 'current';
    if (aRequest && aRequest === this._hopChannel)
      return 'hop';
    if (aRequest && aRequest === this._replacedChannel)
      return 'replaced';
    return 'foreign';
  }

  // What a channel says reaches the listener this request inherited, and what that listener answers reaches the channel, as
  // it would through the chain without us: an exception goes back with its own nsresult, and the channel does with it what
  // Mozilla's code does (a failed start or chunk cancels it, so a body that cannot be decoded ends in an error at once; the
  // answer to a stop is read by nobody). A start the listener refuses is one: nsBaseParentChannel::OnStartRequest answers
  // NS_BINDING_ABORTED for a redirect to a resource the child loads itself, and a channel that was not told went on and handed
  // its data to nsBaseParentChannel::OnDataAvailable, which is a MOZ_CRASH (playwright issue #644: an add-on redirecting an
  // image to its bundled resource). Our own bookkeeping is done all the same.
  // nsIStreamListener
  onDataAvailable(aRequest, aInputStream, aOffset, aCount) {
    const which = this._whichChannel(aRequest);
    if (which === 'foreign')
      return;
    if (which !== 'current') {
      this._originalListener.onDataAvailable(aRequest, aInputStream, aOffset, aCount);
      return;
    }
    // For requests with internal redirect (e.g. intercepted by Service Worker),
    // we do not get onResponse normally, but we do get nsIStreamListener notifications.
    this._sendOnResponse(false);

    // Stealthfox 2026-12-13: the copy for the client is made without this code touching a byte. Stealthfox 2026-08-30: the copy
    // is back (from 2026-08-24 to 2026-08-30 there was a direct pass-through here, and nobody read the body any more; somebody did:
    // response.text(), and also the traces and the HARs). The bytes were read here into an ArrayBuffer, put back into a storage stream
    // and written to a file by one IOUtils call per chunk: +21 ms on `responseEnd - responseStart` of a script of 1 MiB. Now the
    // stream of the channel goes as it is to Mozilla's stream listener tee (juggler/bodytee), which hands it to the listener of the
    // channel and writes what the listener reads, on one queue of the engine. Over the cap of a response, or with no copy, the stream
    // goes straight to the listener, as it would without us.
    this._responseBodySize += aCount;
    let file = null;
    try {
      file = this._keepBody();
    } catch (e) {
      // The copy for the client is lost, never the delivery.
      // Stealthfox 2026-12-11: the loss is remembered, so that the entry made at the stop is answered as evicted: a body
      // that was never kept must not come back as an empty one.
      this._bodyLost = true;
      this._giveUpBodyFile();
    }
    if (file) {
      // `reached` speaks of this chunk only once it was asked to.
      let asked = false;
      try {
        file.startChunk();
        asked = true;
        file.listener.onDataAvailable(aRequest, aInputStream, aOffset, aCount);
        return;
      } catch (e) {
        // The chunk reached the listener of the channel: the exception is its own (a write of the copy that fails does not
        // fail the tee) and goes back to the channel. The chunk goes no more.
        if (asked && this._reached(file))
          throw e;
      }
      // The tee failed before the listener (or could not be asked): the copy is lost, the page still gets the chunk.
      this._bodyLost = true;
      this._giveUpBodyFile();
    }
    this._originalListener.onDataAvailable(aRequest, aInputStream, aOffset, aCount);
  }

  // Whether the chunk the tee was given reached the listener of the channel. A copy that cannot say is a chunk that did not.
  _reached(file) {
    try {
      return file.reached === true;
    } catch (e) {
      return false;
    }
  }

  // The file the chunk goes to when the body is kept (its `listener` is the tee, behind the chunks before it). Nothing when it is
  // not (null): the caller goes straight to the listener of the channel. Over the cap of one response (the same
  // number as ever: ResponseStorage._maxResponseSize) the file is deleted and nothing more is written: the response is
  // stored as an "evicted" marker, only its length goes on counting (`_responseBodySize`, which the caller has added to).
  _keepBody() {
    if (this._bodyGivenUp)
      return null;
    const pageNetwork = this._pageNetwork;
    if (!pageNetwork) {
      this._giveUpBodyFile();
      return null;
    }
    if (this._responseBodySize > pageNetwork._responseStorage._maxResponseSize) {
      this._giveUpBodyFile();
      return null;
    }
    if (!this._bodyFile) {
      pageNetwork._bodiesWritten = true;
      this._bodyFile = new BodyFile(pageNetwork._bodiesDirectory(), this.requestId, pageNetwork._bodyFiles, this._originalListener);
    }
    return this._bodyFile;
  }

  _giveUpBodyFile() {
    this._bodyGivenUp = true;
    const file = this._bodyFile;
    this._bodyFile = null;
    file?.remove();
  }

  // nsIStreamListener
  onStartRequest(aRequest) {
    const which = this._whichChannel(aRequest);
    if (which === 'foreign')
      return;
    if (which !== 'current') {
      this._originalListener.onStartRequest(aRequest);
      return;
    }
    this._sendOnRequest(false);
    this._originalListener.onStartRequest(aRequest);
  }

  // nsIStreamListener
  onStopRequest(aRequest, aStatusCode) {
    const which = this._whichChannel(aRequest);
    traceNetwork('network', 'stop', {requestId: this.requestId, which, status: aStatusCode, ended: this._endSaid});
    if (which === 'foreign')
      return;
    try {
      // Gone once the last stop was told (`_letGoOfTheChain`): a stop that comes after it has nobody to reach.
      this._originalListener?.onStopRequest(aRequest, aStatusCode);
    } finally {
      this._endAtStop(which, aStatusCode);
    }
  }

  // What a stop of one of the channels of this request says of it, after the listener of the channel was told.
  _endAtStop(which, aStatusCode) {
    if (which !== 'current') {
      if (which === 'hop') {
        // The channel a redirect of this request arrives on was stopped before anyone adopted it (it died, or it is not
        // HTTP and no request will ever follow it): nothing else ends this request, so this does, as the channel says.
        if (aStatusCode === 0)
          this._sendOnRequestFinished();
        else
          this._sendOnRequestFailed(aStatusCode);
      } else if (aStatusCode !== 0 && (this._expectingResumedRequest || this._replacementPending)) {
        // The channel an internal redirect replaced is cancelled (a beacon whose document went away) before the
        // replacement ever started: the replacement never reaches http-on-modify-request and nothing else ends the
        // request. Playwright's own Firefox reports it failed, here as the channel says.
        this._sendOnRequestFailed(aStatusCode);
      }
      if (which === 'hop')
        this._letGoOfTheChain();
      return;
    }
    if (this._endSaid) {
      this._letGoOfTheChain();
      return;
    }

    if (aStatusCode === 0) {
      // For requests with internal redirect (e.g. intercepted by Service Worker),
      // we do not get onResponse normally, but we do get nsIRequestObserver notifications.
      this._sendOnResponse(false);
      // Stealthfox 2026-08-30: put back. Stealthfox 2026-12-11: the entry holds the file of the body and its length.
      const pageNetwork = this._pageNetwork;
      if (pageNetwork) {
        const file = this._bodyFile;
        // The entry owns the file from here (a request that ends later does not remove it).
        this._bodyFile = null;
        this._bodyGivenUp = true;
        // Stealthfox 2026-12-13: the copy is closed on its queue; nothing here waits for it. The entry is read through `finish()`.
        file?.finish();
        pageNetwork._responseStorage.addResponseBody(this, file, this._responseBodySize, this._bodyLost);
      }
      this._sendOnRequestFinished();
    } else {
      this._sendOnRequestFailed(aStatusCode);
    }
    this._letGoOfTheChain();
  }

  // The last channel of this request stopped: no channel calls it, or the requests it followed, any more. The engine may keep
  // any of them for long after (the callbacks of the connection a request opened stay with the connection): none then holds
  // the listener of the channel nor the callbacks behind it, which hold the page.
  _letGoOfTheChain() {
    let request = this;
    while (request) {
      const followed = request._followed;
      request._originalListener = undefined;
      request._previousCallbacks = undefined;
      request._followed = undefined;
      request = followed;
    }
  }

  _shouldIntercept() {
    // We do not want to intercept any redirects, because we are not able
    // to intercept subresource redirects, and it's unreliable for main requests.
    if (this.redirectedFromId)
      return false;
    const pageNetwork = this._pageNetwork;
    if (!pageNetwork)
      return false;
    if (pageNetwork._requestInterceptionEnabled)
      return true;
    const browserContext = pageNetwork._target.browserContext();
    if (browserContext.requestInterceptionEnabled)
      return true;
    return false;
  }

  _fallThroughInterceptController() {
    const context = this._networkObserver._targetRegistry.browserContextForUserContextId(
        this._userContextId);
    if (context?.serviceWorkersBlocked)
      return undefined;
    try {
      return this._previousCallbacks?.getInterface(Ci.nsINetworkInterceptController);
    } catch (e) {
      return undefined;
    }
  }

  _sendOnRequest(isIntercepted) {
    if (this._sentOnRequest) {
      // We can come here twice because:
      // - Redirects call _sendOnRequest in the constructor and from inside interception.
      // - All other requests might call _sendOnRequest from onStartRequest and from inside interception.
      // - All requests call _sendOnRequest from _sendOnResponse to avoid responses without requests.
      return;
    }
    this._sentOnRequest = true;
    // A request that ended is not announced after its end: the client would wait for an end that was said.
    if (this._endSaid)
      return;

    const pageNetwork = this._pageNetwork;
    if (!pageNetwork)
      return;
    this._startUnsaid = false;
    traceNetwork('network', 'announce', {requestId: this.requestId, frameId: this._frameId, redirectedFrom: this.redirectedFromId, isIntercepted});
    if (this.navigationId && !this.redirectedFromId)
      pageNetwork._responseStorage?.noteNavigationStart(this.navigationId);
    const loadInfo = this.httpChannel.loadInfo;
    const causeType = loadInfo?.externalContentPolicyType || Ci.nsIContentPolicy.TYPE_OTHER;
    const internalCauseType = loadInfo?.internalContentPolicyType || Ci.nsIContentPolicy.TYPE_OTHER;
    pageNetwork.emit(PageNetwork.Events.Request, {
      url: this.httpChannel.URI.spec,
      frameId: this._frameId,
      isIntercepted,
      requestId: this.requestId,
      redirectedFrom: this.redirectedFromId,
      // The body of every request that has one, as upstream sends it. From
      // 2026-08-24 (B170) it was not read, and from 2026-10-03 only while
      // interception was on, to save a copy of each upload: `request.post_data`
      // then answered None for every POST of a page with no route, as if the
      // form had been empty, and nothing said so (B303 E15). The reader leaves
      // the upload intact and skips bodies over 10 MB.
      postData: readRequestPostData(this.httpChannel),
      headers: requestHeaders(this.httpChannel),
      method: this.httpChannel.requestMethod,
      navigationId: this.navigationId,
      cause: causeTypeToString(causeType),
      internalCause: causeTypeToString(internalCauseType),
    }, this._frameId);
  }

  _sendOnResponse(fromCache, opt_statusCode, opt_statusText) {
    // For internal redirects, and perhaps something else that we lack test coverage for,
    // we can arrive here before onStartRequest has fired. Make sure we
    // notify about the request first.
    this._sendOnRequest(false);

    if (this._sentOnResponse) {
      // We can come here twice because of an internal redirect, for example:
      // - request was intercepted by a service worker;
      // - HSTS redirect;
      // - CORS preflight;
      // - who knows what else?
      return;
    }
    this._sentOnResponse = true;

    const pageNetwork = this._pageNetwork;
    if (!pageNetwork)
      return;

    this.httpChannel.QueryInterface(Ci.nsIHttpChannelInternal);
    this.httpChannel.QueryInterface(Ci.nsITimedChannel);
    const timing = {
      startTime: this.httpChannel.channelCreationTime,
      domainLookupStart: this.httpChannel.domainLookupStartTime,
      domainLookupEnd: this.httpChannel.domainLookupEndTime,
      connectStart: this.httpChannel.connectStartTime,
      secureConnectionStart: this.httpChannel.secureConnectionStartTime,
      connectEnd: this.httpChannel.connectEndTime,
      requestStart: this.httpChannel.requestStartTime,
      responseStart: this.httpChannel.responseStartTime,
    };

    const { status, statusText, headers } = responseHead(this.httpChannel, opt_statusCode, opt_statusText);
    if (redirectStatus.includes(status) && this._overriddenHeadersForRedirect)
      this._overriddenHeadersForRedirect = filterHeadersForRedirect(this._overriddenHeadersForRedirect, this.httpChannel.requestMethod, status);
    let remoteIPAddress = undefined;
    let remotePort = undefined;
    try {
      remoteIPAddress = this.httpChannel.remoteAddress;
      remotePort = this.httpChannel.remotePort;
    } catch (e) {
      // remoteAddress is not defined for cached requests.
    }

    pageNetwork.emit(PageNetwork.Events.Response, {
      requestId: this.requestId,
      // The certificate that served it, as upstream reports it. From
      // 2026-08-24 (B170) this was always null, which a script read as "not
      // over TLS" (B303 E15).
      securityDetails: getSecurityDetails(this.httpChannel),
      fromCache,
      headers,
      remoteIPAddress,
      remotePort,
      status,
      statusText,
      timing,
      // Whether a service worker answered it. From 2026-08-24 (B170) this was
      // always false (B303 E15).
      fromServiceWorker: this._fulfilledByServiceWorker,
    }, this._frameId);
  }

  _sendOnRequestFailed(error) {
    this._end(pageNetwork => {
      // `navigationId` is not part of what the client is told (PageHandler takes it off): it is how the parent ends the
      // navigation of a document request that was CUT (NS_BINDING_ABORTED), and of no other failure. Any other error
      // (a connection that drops half way through the body, a partial transfer) can come after the document appeared in
      // its process, whose message is still on its way: the parent would end a navigation that committed. The content
      // process sees those ends in order with the documents it inserts and tells them. A cut can come before the
      // document too: the process that took it holds what it says until its channel to the parent is ready again, and
      // this observer says what it sees at once. So the cut carries whether the response had begun
      // (`documentResponded`, taken off with the id): then the registry holds it behind a barrier through the channel of
      // that process (FrameNavigations.onDocumentRequestFailed). A redirect hop does not come here, it finishes
      // (_sendOnRequestFinished): what fails is the last request of the navigation.
      //
      // Any other end of the last document request carries its navigation as `documentEnded`, also the registry's and
      // taken off: a cut the content process told while the parent carried the request waits for it
      // (FrameNavigations.onDocumentRequestEnded).
      const cut = error === Cr.NS_BINDING_ABORTED;
      const failure = {
        requestId: this.requestId,
        errorCode: helper.getNetworkErrorStatusText(error),
        navigationId: cut ? this.navigationId : undefined,
        documentResponded: cut && this.navigationId ? !!this._sentOnResponse : undefined,
      };
      if (!cut && this.navigationId)
        failure.documentEnded = this.navigationId;
      pageNetwork.emit(PageNetwork.Events.RequestFailed, failure, this._frameId);
    });
  }

  // THE ONE EXIT OF THE END OF A REQUEST. Every request the client was told of (`requestWillBeSent`) ends once, with a
  // `requestFinished` or a `requestFailed`, unless its page is gone (_endWithItsPage): a client that waits for the network
  // to be idle counts it until then. Said once
  // (a request that ended does not end again, whatever stop comes for it after), and only if its start was said (the client
  // has nothing to end for a request it never heard of). The request is let go either way. `say` is told the page network
  // and emits the event of the end.
  _end(say) {
    if (this._endSaid)
      return;
    this._endSaid = true;
    const pageNetwork = this._pageNetwork;
    if (pageNetwork && !this._startUnsaid)
      say(pageNetwork);
    this._ended();
  }

  // A request that ends while it is held (the page cancelled it, a navigation
  // or the tab took it) is no longer held: a command for it then fails with
  // "Cannot find request", and disableRequestInterception does not resume a
  // channel that is gone.
  _ended() {
    const pageNetwork = this._pageNetwork;
    if (pageNetwork) {
      if (pageNetwork._interceptedRequests.get(this.requestId) === this)
        pageNetwork._interceptedRequests.delete(this.requestId);
      pageNetwork._requests?.delete(this);
    }
    this._networkObserver._channelToRequest.delete(this.httpChannel);
    // A redirect that was expected of this request and never came (the new channel did not reach
    // http-on-modify-request) would keep it, with its channel and load info, for as long as the browser lives.
    this._networkObserver._forgetExpectedRedirects(this);
    // The engine may keep this object (the listener and the callbacks of a channel that is still running) long after the
    // end: it holds neither the page nor a channel (as upstream's `_releaseReferences`). `_originalListener` and
    // `_previousCallbacks` stay: they are the chain the channel owns, which a channel that is still running goes on calling.
    // They go when the listener is told its stop (`onStopRequest`, `_letGoOfTheChain`), which can be after this end.
    // Stealthfox 2026-12-11: a body that was not stored (a failed request, a hop of a redirect, a page that went) is not kept.
    this._giveUpBodyFile();
    this._channelIdsAtEnd = {
      current: this.httpChannel?.channelId,
      hop: this._hopChannel ? channelIdOrNotHttp(this._hopChannel) : undefined,
      replaced: this._replacedChannel?.channelId,
    };
    this.httpChannel = undefined;
    this._replacedChannel = undefined;
    this._hopChannel = undefined;
    this._interceptedChannel = undefined;
    this._pageNetwork = undefined;
  }

  // The page of this request is gone (PageNetwork.dispose). A request held by interception is let go as the engine lets go
  // of the channels of a tab it closes: its intercepted channel is cancelled with NS_BINDING_ABORTED
  // (nsDocShell::Destroy -> nsDocLoader::Stop -> load group CancelWithReason(NS_BINDING_ABORTED)). The request then ends
  // and the client is told nothing, as on stock: a page that closes says neither `requestfinished` nor `requestfailed`.
  _endWithItsPage() {
    if (this._interceptedChannel) {
      try {
        this._interceptedChannel.cancelInterception(Cr.NS_BINDING_ABORTED);
      } catch (e) {
        // A channel that can no longer be answered (see disableRequestInterception).
      }
    }
    this._end(() => {});
  }

  // `hop`: a redirect hop of the request finishes; the request goes on. Only the last request of a document says its
  // navigation (`documentEnded`, _sendOnRequestFailed).
  _sendOnRequestFinished(hop = false) {
    this._end(pageNetwork => {
      // The end does not depend on a response time: a number the channel does not have is 0. Only a hop with no response
      // at all says nothing: that is the request interception API redirecting the request to another URL, and the request
      // that follows is the one the client hears of.
      let responseEndTime = this.httpChannel.responseEndTime;
      if (!Number.isFinite(responseEndTime)) {
        traceNetwork('network', 'finish-mute', {requestId: this.requestId, hop, responseEndTime: String(responseEndTime)});
        if (hop)
          return;
        responseEndTime = 0;
      }
      let protocolVersion = undefined;
      try {
        protocolVersion = this.httpChannel.protocolVersion;
      } catch (e) {
        // protocolVersion is unavailable in certain cases.
      };
      const finished = {
        requestId: this.requestId,
        responseEndTime,
        transferSize: this.httpChannel.transferSize,
        encodedBodySize: this.httpChannel.encodedBodySize,
        protocolVersion,
      };
      if (!hop && this.navigationId)
        finished.documentEnded = this.navigationId;
      pageNetwork.emit(PageNetwork.Events.RequestFinished, finished, this._frameId);
    });
  }
}

export class NetworkObserver {
  // `earlyHold` is the filter Juggler registered at command-line-startup
  // (EarlyProxyHold.js): adopted, never registered a second time, and the
  // channels it already holds stay held.
  constructor(targetRegistry, earlyHold = null) {
    helper.decorateAsEventEmitter(this);

    this._targetRegistry = targetRegistry;

    this._channelToRequest = new Map();  // http channel -> network request
    this._expectedRedirect = new Map();  // expected redirect channel id (string) -> network request

    // PENDING until the first command (Browser.setBrowserProxy or
    // Browser.setNoBrowserProxy) has decided the road of the session: the
    // channels asked before wait here, unanswered, so nothing leaves the host
    // before the client said how it must leave. DoH lookups come through the
    // same filter (the stand-in channel of ProxyConfigLookup) and wait too.
    this._earlyHold = earlyHold;
    this._waitingSaid = false;
    this._pendingProxyFilters = earlyHold ? earlyHold.pending : [];
    this._channelProxyFilter = {
      QueryInterface: ChromeUtils.generateQI([Ci.nsIProtocolProxyChannelFilter]),
      applyFilter: (channel, defaultProxyInfo, proxyFilter) => {
        if (!this._targetRegistry.browserProxyDecided) {
          this._pendingProxyFilters.push({ channel, defaultProxyInfo, proxyFilter });
          this._noteHeld();
          return;
        }
        this._answerProxyFilter(channel, defaultProxyInfo, proxyFilter);
      },
    };
    this._targetRegistry.onBrowserProxyDecided(() => this._answerPendingProxyFilters());
    if (earlyHold)
      earlyHold.adopt(this._channelProxyFilter.applyFilter);
    else
      Cc['@mozilla.org/network/protocol-proxy-service;1'].getService().registerChannelFilter(this._channelProxyFilter, 0 /* position */);

    // Register self as ChannelEventSink to track redirects.
    ChannelEventSinkFactory.getService().registerCollector({
      _onChannelRedirect: this._onRedirect.bind(this),
    });

    this._eventListeners = [
      helper.addObserver(this._onRequest.bind(this), 'http-on-modify-request'),
      helper.addObserver(this._onResponse.bind(this, false /* fromCache */), 'http-on-examine-response'),
      helper.addObserver(this._onResponse.bind(this, true /* fromCache */), 'http-on-examine-cached-response'),
      helper.addObserver(this._onResponse.bind(this, true /* fromCache */), 'http-on-examine-merged-response'),
      // Gecko's own notification, the one the devtools read, sent before the
      // synthesized response reaches http-on-examine-response.
      helper.addObserver(this._onServiceWorkerResponse.bind(this), 'service-worker-synthesized-response'),
      // Stealthfox 2026-12-11: nothing of the bodies on disk outlives the browser.
      helper.addObserver(() => {
        try {
          removeDirectory(bodiesRoot());
        } catch (e) {
          // No profile folder to ask for: nothing was written.
        }
      }, 'quit-application'),
    ];

    // Stealthfox 2026-12-11: the leftovers of a run that crashed go before this run writes its first body (the profile
    // is locked by one process, so nothing under the root belongs to anyone else). Stealthfox 2026-12-13: the removal is the first
    // task of the queue the bodies are written on, so every write is after it by the order of that queue, and nothing waits for it.
    try {
      removeDirectory(bodiesRoot());
    } catch (e) {
      // No profile folder to ask for: nothing will be written.
    }
  }

  // The one line that says why channels wait (see EarlyProxyHold.noteHeld, which
  // writes it when the hold has the channels; this is the same line for an
  // observer that registered its own filter).
  _noteHeld() {
    if (this._earlyHold) {
      this._earlyHold.noteHeld();
      return;
    }
    if (this._waitingSaid)
      return;
    this._waitingSaid = true;
    sayWhenHeldTooLong(() => this._pendingProxyFilters.length > 0);
  }

  // The answer of the filter for one channel, once the session's road is decided.
  _answerProxyFilter(channel, defaultProxyInfo, proxyFilter) {
    const proxy = this._targetRegistry.getProxyInfo(channel);
    if (!proxy) {
      proxyFilter.onProxyFilterResult(defaultProxyInfo);
      return;
    }
    if (this._targetRegistry.shouldBustHTTPAuthCacheForProxy(proxy))
      Services.obs.notifyObservers(null, "net:clear-active-logins");
    // ⛔ AND THE CREDENTIALS ARE NOT DECIDED HERE ANY MORE, because for
    // seven releases they were decided here WRONGLY and nothing said so.
    //
    // The line this replaces passed the username and the password for
    // every scheme, with a comment claiming "the same two fields carry
    // HTTP proxy auth". They do not. Gecko refuses them for anything that
    // is not SOCKS, so with an authenticated HTTP proxy this call threw,
    // `onProxyFilterResult` was never reached, and necko went on with the
    // DEFAULT proxy info: DIRECT, over the host's own address, with no
    // error on the protocol and nothing in the log a client could see.
    // Reported from the outside as a privacy failure, not caught here.
    //
    // `newProxyInfoFor` is now the only place that answers the question,
    // and it is also called when the proxy is SET, so a proxy this engine
    // cannot express refuses its command instead of arriving here to fail.
    //
    // Two proxy infos per record, and the channel decides which: the DoH service channel (the request for the DoH server itself)
    // gets the one the engine decided for the DoH server, every other channel the one it decided for a name (SessionRoute.js:
    // both are built when the proxy is SET, and they differ in the one flag that hands the proxy a name). Nothing here names the
    // server or reads a pref for it.
    // The rule that picks one of the two is SessionRoute.proxyInfoForChannel, the one the pingsender task's filter asks too.
    proxyFilter.onProxyFilterResult(proxyInfoForChannel(proxy, channel));
  }

  // The decision was made: every channel that waited gets its answer, in the
  // order it asked. One answer that throws does not leave the others waiting.
  _answerPendingProxyFilters() {
    const pending = this._pendingProxyFilters.splice(0);
    for (const { channel, defaultProxyInfo, proxyFilter } of pending) {
      try {
        this._answerProxyFilter(channel, defaultProxyInfo, proxyFilter);
      } catch (e) {
        say('Juggler: a proxy answer failed: ' + (e && e.message) + '\n');
      }
    }
  }

  /**
   * A service worker answered `channel`: the request in flight with its id is
   * marked. By the id, as upstream matched it, because the channel notified
   * can be another object than the one the request was opened with after the
   * internal redirect to interception, and the id survives that redirect.
   * ⛔ ON THE REQUEST, NOT IN A SET: upstream kept the ids in a Set emptied
   * only when a response was reported, so the id of a channel with no page
   * stayed there for good. The mark dies with its request.
   */
  _onServiceWorkerResponse(channel) {
    if (!(channel instanceof Ci.nsIHttpChannel))
      return;
    const channelId = channel.QueryInterface(Ci.nsIHttpChannel).channelId + '';
    for (const request of this._channelToRequest.values()) {
      if (request.requestId === channelId)
        request._fulfilledByServiceWorker = true;
    }
  }

  _expectRedirect(channelId, previous) {
    this._expectedRedirect.set(channelId, previous);
  }

  _onRedirect(oldChannel, newChannel, flags) {
    if (!(oldChannel instanceof Ci.nsIHttpChannel))
      return;
    const oldHttpChannel = oldChannel.QueryInterface(Ci.nsIHttpChannel);
    const request = this._channelToRequest.get(oldHttpChannel);
    if (!(newChannel instanceof Ci.nsIHttpChannel)) {
      // A redirect to a channel that is not HTTP: no request will ever follow it, so what it says reaches this request
      // (the listener it inherited) and its stop ends it (NetworkRequest.onStopRequest).
      if (request && !(flags & Ci.nsIChannelEventSink.REDIRECT_INTERNAL)) {
        request._hopChannel = newChannel;
        traceNetwork('network', 'redirect', {requestId: request.requestId, http: false, flags});
      }
      return;
    }
    const newHttpChannel = newChannel.QueryInterface(Ci.nsIHttpChannel);
    if (request)
      traceNetwork('network', 'redirect', {requestId: request.requestId, to: newHttpChannel.channelId + '', http: true, flags});
    if (flags & Ci.nsIChannelEventSink.REDIRECT_INTERNAL) {
      if (request)
        request._onInternalRedirect(newHttpChannel);
    } else if (flags & Ci.nsIChannelEventSink.REDIRECT_STS_UPGRADE) {
      if (request) {
        // This is an internal HSTS upgrade. The original http request is canceled, and a new
        // equivalent https request is sent. We forge 307 redirect to follow Chromium here:
        // https://source.chromium.org/chromium/chromium/src/+/main:net/url_request/url_request_http_job.cc;l=211
        request._sendOnResponse(false, 307, 'Temporary Redirect');
        request._hopChannel = newHttpChannel;
        this._expectRedirect(newHttpChannel.channelId + '', request);
      }
    } else {
      if (request) {
        // The channel the redirect arrives on is remembered until a request adopts it: if it dies before it reaches
        // http-on-modify-request, its stop reaches this request and ends it.
        request._hopChannel = newHttpChannel;
        this._expectRedirect(newHttpChannel.channelId + '', request);
      }
    }
  }

  _forgetExpectedRedirects(request) {
    for (const [channelId, expectedFrom] of this._expectedRedirect) {
      if (expectedFrom === request)
        this._expectedRedirect.delete(channelId);
    }
  }

  _onRequest(channel, topic) {
    if (!(channel instanceof Ci.nsIHttpChannel))
      return;
    const httpChannel = channel.QueryInterface(Ci.nsIHttpChannel);
    const loadInfo = httpChannel.loadInfo;
    const context = this._targetRegistry.browserContextForUserContextId(loadInfo.originAttributes.userContextId);
    // A navigation starts: a road whose DoH did not answer is asked once more, when Mozilla's step allows it. Nothing waits for it.
    if (context && httpChannel.isMainDocumentChannel)
      this._targetRegistry.retryTheDoHOfTheRoad(context);
    if (context?.serviceWorkersBlocked) {
      const type = loadInfo.internalContentPolicyType;
      // The import type is shared with ordinary workers. Only SW update
      // checks carry this header (ServiceWorkerScriptCache.cpp).
      const serviceWorkerImport = type === Ci.nsIContentPolicy.TYPE_INTERNAL_WORKER_IMPORT_SCRIPTS &&
          requestHeaders(httpChannel).some(header => header.name.toLowerCase() === 'service-worker' && header.value === 'script');
      if (type === Ci.nsIContentPolicy.TYPE_INTERNAL_SERVICE_WORKER || serviceWorkerImport) {
        // This channel is cancelled before a request is made for it: the redirect that was expected for it is not.
        this._expectedRedirect.delete(httpChannel.channelId + '');
        httpChannel.cancel(Cr.NS_ERROR_NET_RESET);
        return;
      }
    }
    const channelId = httpChannel.channelId + '';
    const redirectedFrom = this._expectedRedirect.get(channelId);
    if (redirectedFrom) {
      this._expectedRedirect.delete(channelId);
      new NetworkRequest(this, httpChannel, redirectedFrom);
    } else {
      const redirectedRequest = this._channelToRequest.get(httpChannel);
      if (redirectedRequest)
        redirectedRequest._onInternalRedirectReady();
      else
        new NetworkRequest(this, httpChannel);
    }
  }

  _onResponse(fromCache, httpChannel, topic) {
    const request = this._channelToRequest.get(httpChannel);
    if (request)
      request._sendOnResponse(fromCache);
  }

}

function requestHeaders(httpChannel) {
  const headers = [];
  httpChannel.visitRequestHeaders({
    visitHeader: (name, value) => headers.push({name, value}),
  });
  return headers;
}

function clearRequestHeaders(httpChannel) {
  for (const header of requestHeaders(httpChannel)) {
    // We cannot remove the "host" header.
    if (header.name.toLowerCase() === 'host')
      continue;
    // Keep the "cookie" header. If there is an override, it will be set anyway.
    // Otherwise, we may delete a cookie that was set for a redirect.
    if (header.name.toLowerCase() === 'cookie')
      continue;
    httpChannel.setRequestHeader(header.name, '', false /* merge */);
  }
}

// A route's headers REPLACE the request's, verbatim: they are the caller's
// explicit values, usually the ones it just read from the request, and
// rewriting one would make the same request differ with and without a route.
// Positions are kept: the headers the request already had stay where they
// were, with the request's own spelling of the name, and only new ones go at
// the end.
function overrideRequestHeaders(httpChannel, headers) {
  const order = requestHeaders(httpChannel);
  clearRequestHeaders(httpChannel);
  setRequestHeaders(httpChannel, headers);
  restoreRequestHeaderOrder(httpChannel, order);
}

// ⛔ AN EMPTY VALUE IS A HEADER, NOT A REMOVAL. setRequestHeader with '' deletes
// the header (nsHttpHeaderArray::SetHeader), so every header this function set
// back with an empty value was dropped: a page's `X-Empty:` went out without a
// route and vanished with one, through both the order repair and a route's
// own headers. setEmptyRequestHeader keeps it, as a request without a route does.
function setRequestHeaders(httpChannel, headers) {
  for (const header of headers) {
    if (header.value === '')
      httpChannel.setEmptyRequestHeader(header.name);
    else
      httpChannel.setRequestHeader(header.name, header.value, false /* merge */);
  }
}

// Puts the channel's headers in `order`: a list of headers as a request
// carried them, of which only the names, their spelling and their sequence are
// used. The values stay the channel's own. A header `order` does not name keeps
// its place relative to the others after them; Host cannot be removed and
// stays where Gecko put it, first.
function restoreRequestHeaderOrder(httpChannel, order) {
  const current = requestHeaders(httpChannel).filter(header => header.name.toLowerCase() !== 'host');
  const unplaced = new Map(current.map(header => [header.name.toLowerCase(), header]));
  const sequence = [];
  for (const { name } of order) {
    const header = unplaced.get(name.toLowerCase());
    if (!header)
      continue;
    sequence.push({ name, value: header.value });
    unplaced.delete(name.toLowerCase());
  }
  for (const header of current) {
    if (unplaced.get(header.name.toLowerCase()) === header)
      sequence.push(header);
  }
  for (const header of current)
    httpChannel.setRequestHeader(header.name, '', false /* merge */);
  setRequestHeaders(httpChannel, sequence);
}

const redirectStatus = [301, 302, 303, 307, 308];

const protocolVersionNames = {
  [Ci.nsITransportSecurityInfo.TLS_VERSION_1]: 'TLS 1',
  [Ci.nsITransportSecurityInfo.TLS_VERSION_1_1]: 'TLS 1.1',
  [Ci.nsITransportSecurityInfo.TLS_VERSION_1_2]: 'TLS 1.2',
  [Ci.nsITransportSecurityInfo.TLS_VERSION_1_3]: 'TLS 1.3',
};

// Upstream's, unchanged: what Playwright's response.securityDetails() reads.
function getSecurityDetails(httpChannel) {
  const securityInfo = httpChannel.securityInfo;
  if (!securityInfo)
    return null;
  securityInfo.QueryInterface(Ci.nsITransportSecurityInfo);
  if (!securityInfo.serverCert)
    return null;
  return {
    protocol: protocolVersionNames[securityInfo.protocolVersion] || '<unknown>',
    subjectName: securityInfo.serverCert.commonName,
    issuer: securityInfo.serverCert.issuerCommonName,
    // Convert to seconds.
    validFrom: securityInfo.serverCert.validity.notBefore / 1000 / 1000,
    validTo: securityInfo.serverCert.validity.notAfter / 1000 / 1000,
  };
}

function filterHeadersForRedirect(headers, requestMethod, status) {
    // HTTP-redirect fetch step 13 (https://fetch.spec.whatwg.org/#http-redirect-fetch)
  if ((status === 301 || status === 302) && requestMethod === 'POST' ||
      status === 303 && !['GET', 'HEAD'].includes(requestMethod)) {
    const requestBodyHeaders = ['content-encoding', 'content-language', 'content-length', 'content-location', 'content-type'];
    return headers.filter(header => !requestBodyHeaders.includes(header.name.toLowerCase()));
  }
  return headers;
}

function causeTypeToString(causeType) {
  for (let key in Ci.nsIContentPolicy) {
    if (Ci.nsIContentPolicy[key] === causeType)
      return key;
  }
  return 'TYPE_OTHER';
}

// Extra headers are the caller's explicit values and go out verbatim, as
// upstream. Accept-Language is not special here: the header Firefox derives
// for the declared language list comes from nsHttpHandler (see the STEALTHFOX
// note in AddStandardRequestHeaders), and a caller that sets its own
// Accept-Language asked for exactly that value. This used to replace it with
// zoom.stealth.http.accept_language, a second copy of the header built by hand
// in invisible_core, because the Playwright driver sent the `locale` option as
// a single-tag extra header; the driver that talks to this engine does not.
function appendExtraHTTPHeaders(httpChannel, headers) {
  if (!headers)
    return;
  for (const header of headers)
    httpChannel.setRequestHeader(header.name, header.value, false /* merge */);
}

// Gecko folds the lines of a repeated header into one value ("a, b"). The client is given the lines as they arrived,
// which the channel keeps beside the folded values. Where the two disagree (a 304 has updated a cached response, or the
// browser set the header itself) the folded value is the one in force, and it is the one reported.
function receivedHeaders(httpChannel) {
  const collect = rows => ({visitHeader: (name, value) => rows.push({name, value})});
  const inForce = [];
  httpChannel.visitResponseHeaders(collect(inForce));
  const received = [];
  httpChannel.visitOriginalResponseHeaders(collect(received));

  const asReceived = new Set();
  for (const {name, value} of inForce) {
    const lower = name.toLowerCase();
    const lines = received.filter(line => line.name.toLowerCase() === lower).map(line => line.value);
    const separator = ['set-cookie', 'www-authenticate', 'proxy-authenticate'].includes(lower) ? '\n' : ', ';
    // A header that takes one value only keeps the first line.
    if (lines.length && (value === lines[0] || value === lines.join(separator)))
      asReceived.add(lower);
  }
  return [
    ...received.filter(line => asReceived.has(line.name.toLowerCase())),
    ...inForce.filter(header => !asReceived.has(header.name.toLowerCase())),
  ];
}

function responseHead(httpChannel, opt_statusCode, opt_statusText) {
  const headers = [];
  let status = opt_statusCode || 0;
  let statusText = opt_statusText || '';
  try {
    status = httpChannel.responseStatus;
    statusText = httpChannel.responseStatusText;
    headers.push(...receivedHeaders(httpChannel));
  } catch (e) {
    // Response headers, status and/or statusText are not available
    // when redirect did not actually hit the network.
  }
  return { status, statusText, headers };
}

function readRequestPostData(httpChannel) {
  if (!(httpChannel instanceof Ci.nsIUploadChannel))
    return undefined;
  let iStream = httpChannel.uploadStream;
  if (!iStream)
    return undefined;
  const isSeekableStream = iStream instanceof Ci.nsISeekableStream;
  const isTellableStream = iStream instanceof Ci.nsITellableStream;

  // For some reason, we cannot rewind back big streams,
  // so instead we should clone them.
  const isCloneable = iStream instanceof Ci.nsICloneableInputStream;
  if (isCloneable)
    iStream = iStream.clone();

  let prevOffset;
  // Surprisingly, stream might implement `nsITellableStream` without
  // implementing the `tell` method.
  if (isSeekableStream && isTellableStream && iStream.tell) {
    prevOffset = iStream.tell();
    iStream.seek(Ci.nsISeekableStream.NS_SEEK_SET, 0);
  }

  // Read data from the stream.
  let result = undefined;
  try {
    const maxLen = iStream.available();
    // Cap at 10Mb.
    if (maxLen <= 10 * 1024 * 1024) {
      const buffer = NetUtil.readInputStreamToString(iStream, maxLen);
      result = btoa(buffer);
    }
  } catch (err) {
  }

  // Seek locks the file, so seek to the beginning only if necko hasn't
  // read it yet, since necko doesn't seek to 0 before reading (at lest
  // not till 459384 is fixed).
  if (isSeekableStream && prevOffset == 0 && !isCloneable)
    iStream.seek(Ci.nsISeekableStream.NS_SEEK_SET, 0);
  return result;
}

function setPostData(httpChannel, postData, headers) {
  if (!(httpChannel instanceof Ci.nsIUploadChannel2))
    return;
  const synthesized = Cc["@mozilla.org/io/string-input-stream;1"].createInstance(Ci.nsIStringInputStream);
  const body = atob(postData);
  synthesized.setByteStringData(body);

  const overriddenHeader = (lowerCaseName) => {
    if (headers) {
      for (const header of headers) {
        if (header.name.toLowerCase() === lowerCaseName) {
          return header.value;
        }
      }
    }
    return undefined;
  }
  // Clear content-length, so that upload stream resets it.
  httpChannel.setRequestHeader('content-length', '', false /* merge */);
  let contentType = overriddenHeader('content-type');
  if (contentType === undefined) {
    try {
      contentType = httpChannel.getRequestHeader('content-type');
    } catch (e) {
      if (e.result == Cr.NS_ERROR_NOT_AVAILABLE)
        contentType =  'application/octet-stream';
      else
        throw e;
    }
  }
  httpChannel.explicitSetUploadStream(synthesized, contentType, -1, httpChannel.requestMethod, false);
}

const errorMap = {
  'aborted': Cr.NS_ERROR_ABORT,
  'accessdenied': Cr.NS_ERROR_PORT_ACCESS_NOT_ALLOWED,
  'addressunreachable': Cr.NS_ERROR_UNKNOWN_HOST,
  'blockedbyclient': Cr.NS_ERROR_FAILURE,
  'blockedbyresponse': Cr.NS_ERROR_FAILURE,
  'connectionaborted': Cr.NS_ERROR_NET_INTERRUPT,
  'connectionclosed': Cr.NS_ERROR_FAILURE,
  'connectionfailed': Cr.NS_ERROR_FAILURE,
  'connectionrefused': Cr.NS_ERROR_CONNECTION_REFUSED,
  'connectionreset': Cr.NS_ERROR_NET_RESET,
  'internetdisconnected': Cr.NS_ERROR_OFFLINE,
  'namenotresolved': Cr.NS_ERROR_UNKNOWN_HOST,
  'timedout': Cr.NS_ERROR_NET_TIMEOUT,
  'failed': Cr.NS_ERROR_FAILURE,
};

PageNetwork.Events = {
  Request: Symbol('PageNetwork.Events.Request'),
  Response: Symbol('PageNetwork.Events.Response'),
  RequestFinished: Symbol('PageNetwork.Events.RequestFinished'),
  RequestFailed: Symbol('PageNetwork.Events.RequestFailed'),
};

// Stealthfox 2026-08-30: PUT BACK, identical to what they were before 2026-08-24.
// They had gone out when NetworkObserver was stripped to the bone, together with
// Network.getResponseBody. A user reported the consequence: without the
// body of the responses one of the three sources - URL, headers, body - is lost,
// by which the protector of a site is recognized. And the traces and the HARs came out with
// empty bodies without raising anything, which was the worse defect of the two.
//
// The cost is declared: the limits are those of upstream, 100 MB per tab and
// a tenth of that per single response, with eviction when it is exceeded.

class ResponseStorage {
  constructor(maxTotalSize, maxResponseSize, maxEntries = MAX_RESPONSE_STORAGE_ENTRIES) {
    this._totalSize = 0;
    this._maxResponseSize = maxResponseSize;
    this._maxTotalSize = maxTotalSize;
    this._maxEntries = maxEntries;
    this._responses = new Map();
    // What a navigation found stored when its main document was requested: everything before it belongs to the
    // documents the tab is leaving, everything after to the document that is coming (its sub-resources have no
    // navigation id of their own).
    this._sequence = 0;
    this._navigationStarts = new Map();
  }

  // Stealthfox 2026-12-11: an entry is {file, size, encodings, navigationId, sequence}: `file` is the BodyFile (its `path` and
  // `ready`, the promise of the last write), `size` the length of the body in bytes: every sum below is made of sizes. An
  // evicted entry holds no file and a size of 0, and its file is removed in the background.
  _evict(response) {
    this._totalSize -= response.size;
    response.size = 0;
    response.encodings = [];
    response.evicted = true;
    response.file?.remove();
    response.file = null;
  }

  // The page is gone: nothing is kept (the files go with the folder of the page, PageNetwork.dispose).
  dispose() {
    this._responses.clear();
    this._navigationStarts.clear();
    this._totalSize = 0;
  }

  // The main document of a navigation was requested.
  noteNavigationStart(navigationId) {
    this._navigationStarts.set(navigationId, this._sequence);
    // A navigation that never commits (aborted, replaced) leaves its mark: only the latest ones are kept.
    for (const id of this._navigationStarts.keys()) {
      if (this._navigationStarts.size <= MAX_NAVIGATION_STARTS)
        break;
      this._navigationStarts.delete(id);
    }
  }

  // The documents the main frame left: their bodies go, their entries stay as evicted markers. What stays is what
  // belongs to the navigation that committed: its own entries, and everything stored since its main document was
  // requested. A commit without an id (the agent reporting a frame it has just met) says nothing about a
  // navigation, and evicts nothing.
  evictBeforeNavigation(navigationId) {
    if (navigationId === undefined)
      return;
    // A restored document (a navigation id of its own, no request) has no start: everything stored is older.
    const boundary = this._navigationStarts.has(navigationId) ? this._navigationStarts.get(navigationId) : this._sequence;
    this._navigationStarts.delete(navigationId);
    for (const response of this._responses.values()) {
      if (response.evicted)
        continue;
      if (response.navigationId === navigationId || response.sequence > boundary)
        continue;
      this._evict(response);
    }
    this._trimEntries();
  }

  // Over the number of entries, the markers of evicted bodies go first, the oldest first (a Map keeps the order of
  // insertion); only when every entry still holds a body does the oldest of those go, and its size with it.
  _trimEntries() {
    for (const [requestId, response] of this._responses) {
      if (this._responses.size <= this._maxEntries)
        return;
      if (response.evicted)
        this._responses.delete(requestId);
    }
    for (const [requestId, response] of this._responses) {
      if (this._responses.size <= this._maxEntries)
        return;
      this._totalSize -= response.size;
      response.file?.remove();
      this._responses.delete(requestId);
    }
  }

  // `file` is the BodyFile of the response (null for a body of no bytes, or one that was given up) and `size` its length.
  // Stealthfox 2026-12-11: `lost` says the copy of the bytes was lost while they arrived (not that the body was over the cap): the
  // entry counts its size as any body, as the body held in memory would, and answers as an evicted one.
  addResponseBody(request, file, size, lost = false) {
    if (size > this._maxResponseSize) {
      file?.remove();
      this._responses.set(request.requestId, {
        evicted: true,
        size: 0,
        sequence: ++this._sequence,
      });
      this._trimEntries();
      return;
    }
    let encodings = [];
    // Note: fulfilled request comes with decoded body right away.
    if ((request.httpChannel instanceof Ci.nsIEncodedChannel) && request.httpChannel.contentEncodings && !request.httpChannel.applyConversion && !request._fulfilled) {
      const encodingHeader = request.httpChannel.getResponseHeader("Content-Encoding");
      encodings = encodingHeader.split(/\s*\t*,\s*\t*/);
    }
    this._responses.set(request.requestId, {file, size, encodings, lost, navigationId: request.navigationId, sequence: ++this._sequence});
    this._totalSize += size;
    if (this._totalSize > this._maxTotalSize) {
      for (let [requestId, response] of this._responses) {
        this._evict(response);
        if (this._totalSize < this._maxTotalSize)
          break;
      }
    }
    this._trimEntries();
  }

  async getBase64EncodedResponse(requestId) {
    const response = this._responses.get(requestId);
    if (!response)
      throw new Error(`Request "${requestId}" is not found`);
    if (response.evicted)
      return {base64body: '', evicted: true};
    // Stealthfox 2026-12-11: a copy that could not be written, was lost, or was taken from the disk is an evicted body, never an error
    // and never an empty body: the client asked for what the browser no longer holds.
    if (response.lost)
      return {base64body: '', evicted: true};
    let result;
    try {
      // The file is asked for before anything is awaited: an eviction that comes while the bytes are read waits for the read.
      result = response.file ? toBinaryString(await response.file.read()) : '';
    } catch (e) {
      return {base64body: '', evicted: true};
    }
    if (response.encodings && response.encodings.length) {
      for (const encoding of response.encodings)
        result = convertString(result, encoding, 'uncompressed');
    }
    return {base64body: btoa(result)};
  }
}

function convertString(s, source, dest) {
  const is = Cc["@mozilla.org/io/string-input-stream;1"].createInstance(
    Ci.nsIStringInputStream
  );
  is.setByteStringData(s);
  const listener = Cc["@mozilla.org/network/stream-loader;1"].createInstance(
    Ci.nsIStreamLoader
  );
  let result = [];
  listener.init({
    onStreamComplete: function onStreamComplete(
      loader,
      context,
      status,
      length,
      data
    ) {
      const array = Array.from(data);
      const kChunk = 100000;
      for (let i = 0; i < length; i += kChunk) {
        const len = Math.min(kChunk, length - i);
        const chunk = String.fromCharCode.apply(this, array.slice(i, i + len));
        result.push(chunk);
      }
    },
  });
  const converter = Cc["@mozilla.org/streamConverters;1"].getService(
    Ci.nsIStreamConverterService
  ).asyncConvertData(
    source,
    dest,
    listener,
    null
  );
  converter.onStartRequest(null, null);
  converter.onDataAvailable(null, is, 0, s.length);
  converter.onStopRequest(null, null, null);
  return result.join('');
}
