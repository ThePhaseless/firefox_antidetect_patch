/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

"use strict";
// Note: this file should be loadabale with eval() into worker environment.
// Avoid Components.*, ChromeUtils and global const variables.

var SIMPLE_CHANNEL_MESSAGE_NAME = 'juggler:simplechannel';
// What a document restored from the back-forward cache sends to its parent actor (JugglerFrameChild).
var SIMPLE_CHANNEL_BECAME_CURRENT_MESSAGE_NAME = 'juggler:became-current';
// The messages a content process says beside the channel: the parent's actor answers them itself.
var SIMPLE_CHANNEL_BESIDE_MESSAGE_NAMES = new Set([SIMPLE_CHANNEL_BECAME_CURRENT_MESSAGE_NAME, 'juggler:frame-name']);
// How many channel ends this load of the file has made: one part of each end's
// identity (see `_uid`).
var SIMPLE_CHANNEL_INSTANCES = 0;

// A diagnostic trace, off unless the parent's environment asks for it (Trace.js). Loaded lazily and tolerantly: this
// file also runs where there is no ChromeUtils (a worker, a node test), and then it traces nothing.
var simpleChannelTrace = () => {};
try {
  if (typeof ChromeUtils !== 'undefined') {
    var simpleChannelTraceModule = ChromeUtils.importESModule('resource://gre/modules/juggler/Trace.js');
    if (simpleChannelTraceModule && typeof simpleChannelTraceModule.trace === 'function')
      simpleChannelTrace = (...args) => { try { simpleChannelTraceModule.trace(...args); } catch (e) {} };
  }
} catch (e) {}

var SimpleChannel = class SimpleChannel {
  constructor(name, uid) {
    this._name = name;
    this._messageId = 0;
    this._connectorId = 0;
    this._pendingMessages = new Map();
    // One-way messages said before the end is ready: `{seq, message}`, in the order of `seq`.
    this._pendingNotifications = [];
    this._handlers = new Map();
    this._bufferedIncomingMessages = [];
    this.transport = {
      sendMessage: null,
      dispose: () => {},
    };
    this._ready = false;
    // Set by detachFromPeer, cleared by the READY that attaches this end again.
    this._detached = false;
    this._onReattached = null;
    this._onReady = null;
    this._paused = false;
    this._disposed = false;

    // The answers given to the other end, kept until it acknowledges them, keyed
    // by the requesting end's identity AND its request number (see `_answerKey`).
    this._bufferedResponses = new Map();
    // The peers this end was bound to that it is not done with, in the order they were replaced (`letPeerLeave`) or lost
    // (`peerGone`): `{actor, heard, owes, queue, ended, own, lastQuestion, left, done}`.
    this._leaving = [];
    // What the peer bound now has said and waits behind those (`_isHeld`).
    this._held = [];
    this._advancing = false;
    // The identity of THIS end, unique per instance, and it has to be the channel
    // that makes it so: every end numbers its requests from 1, so an end that
    // shared its identity with an earlier one had its requests answered from the
    // earlier one's answers and never dispatched. `uid` is only the caller's
    // label; content/main.js gave 'process-<pid>' to every page channel of a
    // process, and a page's "main world created" announcement was lost that way
    // (B286). The counter separates the ends of one process, the random part
    // separates processes that reuse a pid.
    this._uid = `${uid}#${++SIMPLE_CHANNEL_INSTANCES}.${Math.random().toString(36).slice(2, 10)}`;
    this._connectedToUID = undefined;
  }

  // A message of its own, outside the channel: it reaches the parent's actor without waiting for the channel to be
  // ready, in the order this process sends to the parent. Before the first actor it is kept for it.
  sendBesideTheChannel(name, data) {
    if (this._actor)
      this._actor.sendAsyncMessage(name, data);
    else
      (this._keptForTheActor ||= []).push([name, data]);
  }

  bindToActor(actor) {
    // A peer that comes back is leaving no more. What it had said keeps its place, and is handled once this end is whole.
    this._stopHearing(actor);
    this.resetTransport();
    this._actor = actor;
    for (const [name, data] of this._keptForTheActor || [])
      actor.sendAsyncMessage(name, data);
    this._keptForTheActor = null;
    this._name = actor.actorName;
    simpleChannelTrace('channel', 'bindToActor', {name: this._name, uid: this._uid});
    const oldReceiveMessage = actor.receiveMessage;
    actor.receiveMessage = message => {
      // A message said beside the channel is the actor's to answer (JugglerFrameParent.receiveMessage), whether
      // this channel is bound to the actor or not: the name of an <iframe>, and a restored document asking to
      // be bound again (JugglerFrameChild, on its pageshow). A root whose parent
      // frame is in another process keeps its actor bound through its stay in the cache (no other document takes
      // its place, as it does for the top), so the request came to this end, which took it for a channel message
      // and the root was never bound again.
      if (SIMPLE_CHANNEL_BESIDE_MESSAGE_NAMES.has(message.name))
        return oldReceiveMessage.call(actor, message);
      return this._onMessage(message.data);
    };
    this.setTransport({
      sendMessage: obj => actor.sendAsyncMessage(SIMPLE_CHANNEL_MESSAGE_NAME, obj),
      dispose: () => actor.receiveMessage = oldReceiveMessage,
    });
    this._advance();
  }

  /**
   * The peer this end is bound to is about to be replaced while it is alive. What it had said and was still on its way
   * reaches its actor, not the next one, so it is listened to until its end: it is asked one last question, and it has
   * left when it answers or when its actor is destroyed (`peerGone`), whichever comes first. A process answers after
   * what it had queued, and a document in the back-forward cache keeps its actor, so it answers.
   *
   * What had arrived while it was bound is handled whole, at its place. Of what arrives from now on only the messages
   * `heard(namespace, methodName)` accepts are handled; the rest is dropped, for it would arrive after what the next peer
   * announces. All of it is answered to that peer, never to the next one.
   *
   * `owes(namespace, methodName, params)`: given when it has a document that has not been told, and true for the
   * message that tells it. The next peer is bound and can be spoken to at once, but what it says waits until that
   * message is handled, or until this one has left, so that a document is told before what came after it. Not for
   * the answer to the last question: a process busy after its document was said holds back nothing. No timer: a
   * process that hangs before it has said its document holds back the next one until Firefox destroys it.
   */
  letPeerLeave(heard, {owes = null} = {}) {
    const actor = this._actor;
    if (!actor)
      return;
    this.resetTransport();
    const lastQuestion = ++this._messageId;
    const peer = this._addLeaving(actor, {heard, owes, ended: false, own: actor.receiveMessage, lastQuestion});
    actor.receiveMessage = message => {
      if (SIMPLE_CHANNEL_BESIDE_MESSAGE_NAMES.has(message.name))
        return peer.own.call(actor, message);
      const data = message.data;
      // An acknowledgement carries the number of a request of that process, not of this end: it answers nothing.
      if (data?.responseId && !data.ack) {
        this._sendToLeaving(actor, {ack: 'RESPONSE_ACK', responseId: data.responseId, uid: this._uid});
        if (data.responseId === lastQuestion)
          this.peerGone(actor);
        return;
      }
      this._onLeavingMessage(peer, data);
    };
    this._sendToLeaving(actor, {requestId: lastQuestion, uid: this._uid, methodName: 'barrier', params: [{}], namespace: 'page'});
  }

  // Nothing more comes from the peer of `actor`: it answered its last question, or its actor is destroyed. When it is the
  // one bound, what it had said and still waits keeps its place, and goes to no next peer.
  peerGone(actor) {
    if (actor === this._actor && this._held.length)
      this._addLeaving(actor, {owes: null, ended: true});
    this._stopHearing(actor);
    this._advance();
  }

  // Resolves when every peer that is leaving now has left and what it had said is handled; null when none is.
  departed() {
    return this._leaving.length ? Promise.all(this._leaving.map(peer => peer.left)) : null;
  }

  // The peer of `actor` takes its place among those leaving, with what it had said and waits.
  _addLeaving(actor, fields) {
    const peer = {actor, queue: this._held, ...fields};
    peer.left = new Promise(resolve => peer.done = resolve);
    this._held = [];
    this._leaving.push(peer);
    return peer;
  }

  _stopHearing(actor) {
    for (const peer of this._leaving) {
      if (peer.actor !== actor || peer.ended)
        continue;
      peer.ended = true;
      actor.receiveMessage = peer.own;
      simpleChannelTrace('channel', 'peer left', {name: this._name, uid: this._uid, question: peer.lastQuestion});
    }
  }

  // What the peer bound now says waits while something said before it is not handled, or a peer that owes a document has
  // neither said it nor left.
  _isHeld() {
    return this._held.length > 0 || this._leaving.some(peer => peer.owes || peer.queue.length);
  }

  _hold(queue, data) {
    // An answer that waits is an answer all the same: its request is not asked again of the next peer (`_markAsReady`)
    // nor refused with this one's actor (`rejectPendingWhere`). It is resolved at its place, or refused by `dispose`.
    const pending = data?.responseId ? this._pendingMessages.get(data.responseId) : undefined;
    if (pending)
      pending.answered = true;
    // A peer bound again says again what it has had no answer to: the same request waits once.
    const same = other => other?.requestId === data.requestId && other.uid === data.uid;
    if (!data?.requestId || !(this._held.some(same) || this._leaving.some(peer => peer.queue.some(same))))
      queue.push(data);
  }

  // Handles what waits, in the order the peers were bound: what each one had said, and nothing after a peer that owes a
  // document until it has said it or left.
  _advance() {
    // A handler may end a peer while this runs: the run under way takes it.
    if (this._advancing)
      return;
    this._advancing = true;
    while (!this._disposed) {
      const peer = this._leaving.find(known => known.queue.length || known.ended || known.owes);
      if (peer?.queue.length) {
        const data = peer.queue.shift();
        this._onMessageInternal(data, peer);
        // The handler has run up to its first wait: the document is told, what comes next does not wait for the rest.
        if (peer.owes?.(data.namespace, data.methodName, data.params))
          peer.owes = null;
      } else if (peer?.ended) {
        this._leaving.splice(this._leaving.indexOf(peer), 1);
        peer.done();
      } else if (!peer && this._held.length) {
        this._onMessageInternal(this._held.shift());
      } else {
        break;
      }
    }
    this._advancing = false;
  }

  _sendToLeaving(actor, message) {
    // An actor on its way to being destroyed refuses to send; its `didDestroy` ends the wait.
    try {
      actor.sendAsyncMessage(SIMPLE_CHANNEL_MESSAGE_NAME, message);
    } catch (e) {
      simpleChannelTrace('channel', 'leaving peer not reached', {name: this._name, uid: this._uid, error: e && e.message});
    }
  }

  _onLeavingMessage(peer, data) {
    if (data?.ack === 'RESPONSE_ACK') {
      this._bufferedResponses.delete(this._answerKey(data.uid, data.responseId));
      return;
    }
    if (!data || data.ack)
      return;
    const {namespace, methodName} = data;
    if (!this._handlers.get(namespace)?.[methodName] || !peer.heard(namespace, methodName)) {
      simpleChannelTrace('channel', 'dropped from leaving peer', {name: this._name, uid: this._uid, namespace, methodName, from: data.uid});
      return;
    }
    simpleChannelTrace('channel', 'recv from leaving peer', {name: this._name, uid: this._uid, namespace, methodName, requestId: data.requestId, from: data.uid});
    this._hold(peer.queue, data);
    this._advance();
  }

  resetTransport() {
    simpleChannelTrace('channel', 'resetTransport', {name: this._name, uid: this._uid, wasReady: this._ready});
    this._actor = null;
    this.transport.dispose();
    this.transport = {
      sendMessage: null,
      dispose: () => {},
    };
    this._ready = false;
  }

  // `announce: false` is for the end that must not post anything into the other one on its own: the worker end. It sends no
  // READY, it waits for the peer's READY, answers it with a READY_ACK as always, and becomes ready. The peer's READY is
  // certain to reach it: the content end sends its READY right after `workerDebugger.initialize`, both are debugger
  // runnables of the same worker debugger queue (dom/workers/WorkerDebugger.cpp), so the READY runs after the debugger
  // script that listens for it. What it avoids is a READY_ACK posted into the worker: the worker loop runs a debugger
  // runnable before the page's own tasks.
  setTransport(transport, {announce = true} = {}) {
    this.transport = transport;
    // connection handshake:
    // 1. There are two channel ends in different processes.
    // 2. Both ends start in the `ready = false` state, meaning that they will
    //    not send any messages over transport.
    // 3. Once channel end is created, it sends { ack: `READY` } message to the other end.
    // 4. Eventually, at least one of the ends receives { ack: `READY` } message and responds with
    //    { ack: `READY_ACK` }. We assume at least one of the ends will receive { ack: "READY" } event from the other, since
    //    channel ends have a "parent-child" relation, i.e. one end is always created before the other one.
    // 5. Once channel end receives either { ack: `READY` } or { ack: `READY_ACK` }, it transitions to `ready` state.
    if (!announce)
      return;
    simpleChannelTrace('channel', 'send READY', {name: this._name, uid: this._uid});
    this.transport.sendMessage({ ack: 'READY', uid: this._uid });
  }

  pause() {
    this._paused = true;
  }

  resumeSoon() {
    if (!this._paused)
      return;
    this._paused = false;
    this._setTimeout(() => this._deliverBufferedIncomingMessages(), 0);
  }

  _setTimeout(cb, timeout) {
    // Lazy load on first call.
    this._setTimeout = ChromeUtils.importESModule('resource://gre/modules/Timer.sys.mjs').setTimeout;
    this._setTimeout(cb, timeout);
  }

  /**
   * The other end has stopped listening to this one, though the transport is
   * still there: the parent end follows the CURRENT document's actor, so a
   * document that goes into the back-forward cache keeps its actor while the
   * parent rebinds to the next one. Without this the end stayed ready, and a
   * restored document spoke at once into an actor nothing listened to, and the
   * READY of the rebinding replayed nothing, since the end was already ready
   * (B303 E3). Now what is said meanwhile waits, and goes out at the READY,
   * after the reattachment hook.
   */
  detachFromPeer() {
    simpleChannelTrace('channel', 'detachFromPeer', {name: this._name, uid: this._uid, wasReady: this._ready});
    if (!this._ready)
      return;
    this._ready = false;
    this._detached = true;
    // What was said to the peer of before is not said again to the peer of
    // after: the READY that comes replays only what waited while detached
    // (`sent` false). A "worker ended" said before the cache, whose answer
    // never came back, was replayed after the restore and ended the worker
    // the restore had just announced again with the same id. The caller of a
    // request that waited for an answer is told the peer went away; an answer
    // that arrives late finds no request and is ignored.
    for (const [messageId, callback] of this._pendingMessages) {
      if (!callback.sent)
        continue;
      this._pendingMessages.delete(messageId);
      callback.reject(new Error(`Failed "${callback.methodName}": the other end of channel "${this._name}" went away before it answered.`));
    }
  }

  // Attached to a peer and sending: what a document that goes into the cache can still say.
  isReady() {
    return this._ready;
  }

  /**
   * `callback` runs when a detached end is attached again, before what it
   * queued while detached goes out, so that what it says there is heard
   * first: the restored document announces itself before its console speaks
   * in a context the client does not know yet.
   */
  onReattached(callback) {
    this._onReattached = callback;
  }

  /**
   * `callback` runs at every passage of this end to ready: when it meets its
   * first peer, and again at each READY of another peer (a second actor, a
   * document restored from the cache), just before the end is ready: what it
   * says waits in the queue behind what waited already, and goes out after it.
   * The content end reads there the state the client
   * declared: it is written into the shared data, and a message to a root with
   * no actor is never sent (the parent binds a root one hop after its agents
   * were born), so an end born before the declaration has to ask. The callback
   * must be idempotent: it runs once per peer.
   */
  onReady(callback) {
    this._onReady = callback;
  }

  _markAsReady() {
    if (this._ready)
      return;
    // The ready hook runs BEFORE the end is ready: what it says is queued behind what already waited (the agents
    // said their start at birth: the contexts cleared, the main one), and goes out after it, in order. Said after
    // the passage to ready it would go out first, and the "cleared" that follows would make the client forget it.
    if (this._onReady) {
      // A hook that fails must not keep the queue from going out.
      try {
        this._onReady();
      } catch (e) {
        dump(`WARNING: the onReady hook of channel "${this._name}" failed: ${e && e.message}\n`);
      }
    }
    this._ready = true;
    // Snapshot first: what the reattachment hook sends goes out as it is sent, and must not
    // be sent a second time by the replay below.
    const queued = [...this._pendingMessages.values()].filter(callback => !callback.answered);
    simpleChannelTrace('channel', 'markAsReady', {name: this._name, uid: this._uid, connectedTo: this._connectedToUID, resent: queued.length, detached: this._detached});
    if (this._detached) {
      this._detached = false;
      if (this._onReattached)
        this._onReattached();
    }
    // The requests and the one-way messages that waited go out together, in the order they were said.
    const notifications = this._pendingNotifications;
    this._pendingNotifications = [];
    const outgoing = [
      ...queued.map(callback => ({seq: callback.message.requestId, callback})),
      ...notifications,
    ].sort((a, b) => a.seq - b.seq);
    for (const {callback, message} of outgoing) {
      if (callback) {
        callback.sent = true;
        this.transport.sendMessage(callback.message);
      } else {
        this.transport.sendMessage(message);
      }
    }
  }

  dispose() {
    if (this._disposed)
      return;
    this._disposed = true;
    for (const {resolve, reject, methodName} of this._pendingMessages.values())
      reject(new Error(`Failed "${methodName}": ${this._name} is disposed.`));
    this._pendingMessages.clear();
    this._pendingNotifications = [];
    // Nothing more is handled.
    this._held = [];
    for (const peer of this._leaving)
      this._stopHearing(peer.actor);
    for (const peer of this._leaving.splice(0))
      peer.done();
    this._handlers.clear();
    this.transport.dispose();
  }

  /**
   * Ends the pending requests the owner of this channel knows can never be answered. `errorOf` is given the request
   * (`{methodName, namespace, params}`) and returns the Error to reject it with, or nothing to leave it waiting.
   * The transport does not know what a request is about: the caller does.
   */
  rejectPendingWhere(errorOf) {
    for (const [messageId, callback] of [...this._pendingMessages]) {
      if (callback.answered)
        continue;
      const error = errorOf({methodName: callback.methodName, namespace: callback.namespace, params: callback.message.params});
      if (!error)
        continue;
      this._pendingMessages.delete(messageId);
      callback.reject(error);
    }
  }

  _rejectCallbacksFromConnector(connectorId) {
    for (const [messageId, callback] of this._pendingMessages) {
      if (callback.connectorId === connectorId) {
        callback.reject(new Error(`Failed "${callback.methodName}": connector for namespace "${callback.namespace}" in channel "${this._name}" is disposed.`));
        this._pendingMessages.delete(messageId);
      }
    }
  }

  connect(namespace) {
    const connectorId = ++this._connectorId;
    return {
      send: (...args) => this._send(namespace, connectorId, ...args),
      emit: (...args) => void this._send(namespace, connectorId, ...args).catch(e => {}),
      notify: (...args) => this._notify(namespace, ...args),
      dispose: () => this._rejectCallbacksFromConnector(connectorId),
    };
  }

  register(namespace, handler) {
    if (this._handlers.has(namespace))
      throw new Error('ERROR: double-register for namespace ' + namespace);
    this._handlers.set(namespace, handler);
    this._deliverBufferedIncomingMessages();
    return () => this.unregister(namespace);
  }

  _deliverBufferedIncomingMessages() {
    const bufferedRequests = this._bufferedIncomingMessages;
    this._bufferedIncomingMessages = [];
    for (const data of bufferedRequests) {
      if (data.from)
        this._onMessageInternal(data.data, data.from);
      else
        this._onMessage(data);
    }
  }

  unregister(namespace) {
    this._handlers.delete(namespace);
  }

  /**
   * @param {string} namespace
   * @param {number} connectorId
   * @param {string} methodName
   * @param {...*} params
   * @return {!Promise<*>}
   */
  async _send(namespace, connectorId, methodName, ...params) {
    if (this._disposed)
      throw new Error(`ERROR: channel ${this._name} is already disposed! Cannot send "${methodName}" to "${namespace}"`);
    const id = ++this._messageId;
    const message = {requestId: id, uid: this._uid, methodName, params, namespace};
    // `sent`: it has gone out to the peer this end is attached to (see detachFromPeer).
    const sent = this._ready;
    simpleChannelTrace('channel', 'send', {name: this._name, uid: this._uid, namespace, methodName, requestId: id, sent});
    const promise = new Promise((resolve, reject) => {
      this._pendingMessages.set(id, {connectorId, resolve, reject, methodName, namespace, message, sent});
    });
    if (sent)
      this.transport.sendMessage(message);
    return promise;
  }

  /**
   * A one-way message: no request number, no answer, no acknowledgement of an answer. The peer's handler runs and
   * nothing is sent back, so a one-way event costs the peer's end no message to post.
   * @param {string} namespace
   * @param {string} methodName
   * @param {...*} params
   */
  _notify(namespace, methodName, ...params) {
    if (this._disposed)
      return;
    // The number only keeps the order against the requests (`_markAsReady`): it is not sent as a request number.
    const seq = ++this._messageId;
    const message = {notification: true, uid: this._uid, methodName, params, namespace};
    const sent = this._ready;
    simpleChannelTrace('channel', 'notify', {name: this._name, uid: this._uid, namespace, methodName, sent});
    if (sent)
      this.transport.sendMessage(message);
    else
      this._pendingNotifications.push({seq, message});
  }

  _onMessage(data) {
    if (data?.ack === 'READY') {
      // The "READY" and "READY_ACK" messages are a part of initialization sequence.
      // This sequence happens when a new SimpleChannel instance is getting
      // initialized on the other end, or when a new transport is assigned to
      // communicate between 2 SimpleChannel instances.
      //
      // The answers kept for the double-dispatch issue are NOT cleared here: they
      // are keyed by the requesting end, so a new end cannot meet an old end's
      // answer, and an old end that comes back (a document restored from the
      // back-forward cache) still finds its own. Clearing them on a change of
      // peer was what left an old end to be dispatched twice.
      this._connectedToUID = data.uid;
      simpleChannelTrace('channel', 'recv READY', {name: this._name, uid: this._uid, connectedTo: data.uid});
      this.transport.sendMessage({ ack: 'READY_ACK', uid: this._uid });
      this._markAsReady();
      return;
    }
    if (data?.ack === 'READY_ACK') {
      this._connectedToUID = data.uid;
      simpleChannelTrace('channel', 'recv READY_ACK', {name: this._name, uid: this._uid, connectedTo: data.uid});
      this._markAsReady();
      return;
    }
    if (data?.ack === 'RESPONSE_ACK') {
      this._bufferedResponses.delete(this._answerKey(data.uid, data.responseId));
      return;
    }
    if (this._paused) {
      simpleChannelTrace('channel', 'buffered while paused', {name: this._name, uid: this._uid, requestId: data?.requestId, responseId: data?.responseId});
      this._bufferedIncomingMessages.push(data);
    } else if (this._isHeld()) {
      simpleChannelTrace('channel', 'held for a leaving peer', {name: this._name, uid: this._uid, requestId: data?.requestId, responseId: data?.responseId});
      this._hold(this._held, data);
    } else
      this._onMessageInternal(data);
  }

  // An answer belongs to one request of one end: request numbers restart with
  // every end.
  _answerKey(uid, requestId) {
    return `${uid}/${requestId}`;
  }

  // `from`: a peer that is leaving or gone: what goes back goes to its actor, never to the one bound now.
  async _onMessageInternal(data, from) {
    const reply = message => from ? this._sendToLeaving(from.actor, message) : this.transport.sendMessage(message);
    if (data.responseId) {
      reply({ ack: 'RESPONSE_ACK', responseId: data.responseId, uid: this._uid });
      const message = this._pendingMessages.get(data.responseId);
      simpleChannelTrace('channel', 'recv response', {name: this._name, uid: this._uid, responseId: data.responseId, found: !!message, error: !!data.error});
      if (!message) {
        // During cross-process navigation, we might receive a response for
        // the message sent by another process.
        return;
      }
      this._pendingMessages.delete(data.responseId);
      if (data.error)
        message.reject(new Error(data.error));
      else
        message.resolve(data.result);
    } else if (data.requestId) {
      // When the underlying transport gets replaced, some responses might
      // not get delivered. As a result, sender will repeat the same request once
      // a new transport gets set.
      //
      // If this request was already processed, we can fulfill it with the cached response
      // and fast-return.
      const answerKey = this._answerKey(data.uid, data.requestId);
      if (this._bufferedResponses.has(answerKey)) {
        simpleChannelTrace('channel', 'resend buffered response', {name: this._name, uid: this._uid, requestId: data.requestId, from: data.uid});
        reply(this._bufferedResponses.get(answerKey));
        return;
      }

      const namespace = data.namespace;
      const handler = this._handlers.get(namespace);
      simpleChannelTrace('channel', 'recv request', {name: this._name, uid: this._uid, namespace, methodName: data.methodName, requestId: data.requestId, from: data.uid, handler: !!handler, paused: this._paused});
      if (!handler) {
        this._bufferedIncomingMessages.push(from ? {from, data} : data);
        return;
      }
      const method = handler[data.methodName];
      if (!method) {
        reply({responseId: data.requestId, error: `error in channel "${this._name}": No method "${data.methodName}" in namespace "${namespace}"`});
        return;
      }
      let response;
      const connectedToUID = this._connectedToUID;
      try {
        const result = await method.call(handler, ...data.params);
        response = {responseId: data.requestId, result};
      } catch (error) {
        response = {responseId: data.requestId, error: `error in channel "${this._name}": exception while running method "${data.methodName}" in namespace "${namespace}": ${error.message} ${error.stack}`};
      }
      // The connection might have changed during the ASYNCHRONOUS handler execution.
      // We only need to buffer & send response if we are connected to the same
      // end.
      const sameEnd = !!from || connectedToUID === this._connectedToUID;
      simpleChannelTrace('channel', sameEnd ? 'send response' : 'response suppressed', {name: this._name, uid: this._uid, requestId: data.requestId, error: !!response.error, answeredTo: connectedToUID, connectedTo: this._connectedToUID});
      if (sameEnd) {
        this._bufferedResponses.set(answerKey, response);
        reply(response);
      }
    } else if (data.notification) {
      const namespace = data.namespace;
      const handler = this._handlers.get(namespace);
      simpleChannelTrace('channel', 'recv notification', {name: this._name, uid: this._uid, namespace, methodName: data.methodName, from: data.uid, handler: !!handler, paused: this._paused});
      if (!handler) {
        this._bufferedIncomingMessages.push(from ? {from, data} : data);
        return;
      }
      const method = handler[data.methodName];
      if (!method) {
        dump(`WARNING: error in channel "${this._name}": No method "${data.methodName}" in namespace "${namespace}"\n`);
        return;
      }
      // Nothing goes back: a failure of the method is only said here.
      const failed = error => dump(`WARNING: exception while running method "${data.methodName}" in namespace "${namespace}" of channel "${this._name}": ${error && error.message} ${error && error.stack}\n`);
      try {
        const result = method.call(handler, ...data.params);
        if (result && typeof result.then === 'function')
          result.then(undefined, failed);
      } catch (error) {
        failed(error);
      }
    } else {
      dump(`WARNING: unknown message in channel "${this._name}": ${JSON.stringify(data)}\n`);
    }
  }
};
