// A process that another replaces for a root is heard until its end.
//
// The parent binds the channel of a root to the actor of the new process while what the old one said can still be on its
// way. Seen on a candidate under load: the commit of a document left the old process 19 ms before the new actor was bound,
// reached an actor the channel had stopped listening to and was dropped; the barrier of the cut of its navigation went to
// the new process, which knows nothing of that document, and the client's navigation was told interrupted over a document
// that was there. SimpleChannel.letPeerLeave asks the old actor one last question and listens until the answer, or until
// the actor is destroyed; of what it says from then on only the commits of documents are handled; the barrier of a held
// cut and of held requests counts once the processes replaced have left (PageHandler._barrierOfEveryProcess). No timer.
//
// Seen again, the other way round: the commit of the process that was leaving arrived after the next one's, and a goto was
// told interrupted by the navigation its own page had started. A process replaced before it told its document holds back
// what the next one says until it has left; what had arrived from it while it was bound is handled whole, at its place.
//
// The real SimpleChannel, ContentMux, FrameNavigations and PageHandler; the content processes are doubles whose messages
// wait on the wire until the test delivers them, in the order they were sent. No browser.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } }, Ci: {}, ChromeUtils: { importESModule: () => ({}) },
}, ['Helper']);
const { FrameNavigations } = load('FrameNavigations.js', {}, ['FrameNavigations']);
const { SimpleChannel } = load('SimpleChannel.js', {
  dump: () => {}, ChromeUtils: { importESModule: () => ({ setTimeout }) },
}, ['SimpleChannel']);
const { ContentMux } = load('ContentMux.js', {}, ['ContentMux']);
const { PageHandler } = (() => {
  const scope = { Components: { classes: {}, interfaces: {}, utils: {}, results: {} }, dump: () => {}, setTimeout, clearTimeout };
  scope.ChromeUtils = { importESModule: url => url.endsWith('Helper.js') ? { Helper, EventWatcher: class {} }
      : url.endsWith('Timer.sys.mjs') ? { setTimeout, clearTimeout }
      : url.endsWith('FrameNavigations.js') ? { FrameNavigations } : new Proxy(function () {}, { get: () => class {} }) };
  return load('protocol/PageHandler.js', scope, ['PageHandler']);
})();

const TOP = 'mainframe-1', CHILD = 'subframe-2';
const URL_185 = 'https://a.test/185', URL_186 = 'https://a.test/186';
const never = () => new Promise(() => {});
const turns = async () => { for (let i = 0; i < 5; i++) await new Promise(resolve => setTimeout(resolve, 0)); };

// A content process of one root. What it sends waits in `wire` until `deliver`, which hands it to whatever listens on its
// actor at that moment.
function contentProcess(label) {
  const channel = new SimpleChannel('content-' + label, 'process-' + label);
  const content = { label, channel, asked: [], behavior: {}, wire: [], delivered: [] };
  const handler = new Proxy({}, {
    get: (_, method) => typeof method !== 'string' ? undefined : (...args) => {
      content.asked.push(method);
      return content.behavior[method] ? content.behavior[method](...args) : { answeredBy: label };
    },
  });
  channel.register('page', handler);
  content.actor = {
    actorName: 'JugglerFrame',
    receiveMessage() {},
    sendAsyncMessage(name, obj) {
      queueMicrotask(() => channel._onMessage(structuredClone(obj)));
    },
  };
  channel.setTransport({ sendMessage: obj => content.wire.push(structuredClone(obj)), dispose() {} });
  content.say = (namespace, event, payload) => channel.connect(namespace).emit(event, payload);
  content.deliver = async () => {
    await turns();
    while (content.wire.length) {
      const data = content.wire.shift();
      content.delivered.push(data);
      content.actor.receiveMessage({ data: structuredClone(data) });
      await turns();
    }
  };
  return content;
}

// The parent: the mux, a PageHandler on top of it, and what the client is told of the navigations of each frame.
function parent() {
  const contexts = new Map();
  const top = { id: 1, parent: null, currentWindowGlobal: { isProcessRoot: true, innerWindowId: 10 } };
  contexts.set(TOP, top);
  contexts.set(CHILD, { id: 2, parent: top, currentWindowGlobal: { isProcessRoot: true, innerWindowId: 20 } });
  const pageTarget = { linkedBrowser: () => ({ browsingContext: { id: 1 } }), frameIdToBrowsingContext: id => contexts.get(id) };
  const mux = new ContentMux({ pageTarget, name: 'page', uid: 'parent', createChannel: (name, uid) => new SimpleChannel(name, uid) });

  const client = [];
  const contextsHeard = [];
  const h = Object.create(PageHandler.prototype);
  h._droppedFrameIds = new Set();
  h._pageTarget = pageTarget;
  h._contentChannel = mux;
  h._contentPage = mux.connect('page');
  h._frameNavigations = new FrameNavigations((name, payload) => client.push(`${name} ${payload.navigationId}`));
  mux.register('frames', {
    frameDocumentInserted: p => h._unlessDropped(p.frameId, () => h._onDocumentInserted(p), 'frameDocumentInserted', p),
    frameNavigationStarted: p => h._frameNavigations.onContentNavigationStarted(p.frameId, p.navigationId),
  });
  mux.register('page', {
    pageExecutionContextCreated: p => contextsHeard.push(p.executionContextId),
    runtimeConsole: p => client.push(`console ${p.text}`),
    pageBindingCalled: p => client.push(`binding ${p.name}`),
  });

  // A navigation of the frame whose response began and whose request was then cut: the end waits for the barrier.
  const cut = (frameId, navigationId, url) => {
    h._frameNavigations.onDocumentRequest(frameId, navigationId, url);
    assert.equal(h._frameNavigations.onDocumentRequestFailed(frameId, navigationId, 'NS_BINDING_ABORTED', true), true);
    h._confirmCut(frameId, navigationId);
  };
  return { mux, h, client, contextsHeard, cut, contexts };
}

// A root held by `old`, then taken by `next`.
async function replaced(rootId = 1, { old = contentProcess('old'), next = contentProcess('next') } = {}) {
  const w = parent();
  if (rootId !== 1)
    w.mux.bindRoot(1, contentProcess('top').actor, { isMain: true });
  w.mux.bindRoot(rootId, old.actor, { isMain: rootId === 1 });
  await old.deliver();
  return { ...w, old, next, take: () => w.mux.bindRoot(rootId, next.actor, { isMain: rootId === 1 }) };
}

const committed = (frameId, navigationId, url, innerWindowId) =>
    ['frames', 'frameDocumentInserted', { frameId, url, name: '', navigationId, innerWindowId }];

async function commitOnItsWay(rootId, frameId) {
  const w = await replaced(rootId);
  w.h._frameNavigations.onDocumentRequest(frameId, 'nav-185', URL_185);
  w.old.say(...committed(frameId, 'nav-185', URL_185));
  await turns();
  w.take();
  w.cut(frameId, 'nav-185', URL_185);
  await w.next.deliver();
  assert.deepEqual(w.client, ['navigationstarted nav-185'], 'the new process alone does not confirm the cut');
  await w.old.deliver();
  await w.next.deliver();
  w.h._frameNavigations.onDocumentRequest(frameId, 'nav-186', URL_186);
  w.next.say(...committed(frameId, 'nav-186', URL_186));
  await w.next.deliver();
  assert.deepEqual(w.client, [
    'navigationstarted nav-185', 'navigationcommitted nav-185',
    'navigationstarted nav-186', 'navigationcommitted nav-186',
  ]);
}

test('a commit on its way when its process is replaced reaches the client, and the cut of its navigation says nothing', async () => {
  await commitOnItsWay(1, TOP);
});

test('the same for a frame of another site, whose root is replaced', async () => {
  await commitOnItsWay(2, CHILD);
});

test('a cut with no document is told once the process replaced has answered', async () => {
  const w = await replaced();
  w.take();
  w.cut(TOP, 'nav-185', URL_185);
  await w.next.deliver();
  assert.deepEqual(w.client, ['navigationstarted nav-185']);
  await w.old.deliver();
  assert.deepEqual(w.client, ['navigationstarted nav-185', 'navigationaborted nav-185']);
  assert.deepEqual(w.old.asked, ['barrier']);
});

test('a process replaced that never answers holds the cut until its actor is destroyed', async () => {
  const w = await replaced();
  w.old.behavior.barrier = never;
  w.take();
  w.cut(TOP, 'nav-185', URL_185);
  await w.next.deliver();
  await w.old.deliver();
  assert.deepEqual(w.client, ['navigationstarted nav-185']);
  assert.equal(w.mux.unbindRoot(1, w.old.actor), null, 'it was not the one bound any more');
  await turns();
  assert.deepEqual(w.client, ['navigationstarted nav-185', 'navigationaborted nav-185']);
});

test('a document in the back-forward cache answers, and is served as before when it comes back', async () => {
  const w = await replaced();
  w.take();
  await w.next.deliver();
  await w.old.deliver();
  w.mux.bindRoot(1, w.old.actor, { isMain: true });
  const answer = w.mux.connect('page').send('describeNode', { frameId: TOP });
  await w.old.deliver();
  await w.next.deliver();
  await w.old.deliver();
  assert.equal((await answer).answeredBy, 'old');
});

test('of what a replaced process says, only the commits of documents are heard', async () => {
  const w = await replaced();
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say('page', 'pageExecutionContextCreated', { executionContextId: 'of-the-old', auxData: { frameId: TOP } });
  w.old.say('frames', 'frameNavigationStarted', { frameId: TOP, navigationId: 'nav-of-the-old' });
  w.old.say(...committed(TOP, 'nav-185', URL_185));
  await turns();
  w.take();
  await w.old.deliver();
  assert.deepEqual(w.contextsHeard, []);
  assert.deepEqual(w.client, ['navigationstarted nav-185', 'navigationcommitted nav-185']);
});

test('a message of a replaced process that comes twice is handled once', async () => {
  const w = await replaced();
  let commits = 0;
  const onDocumentInserted = w.h._onDocumentInserted.bind(w.h);
  w.h._onDocumentInserted = p => { commits++; onDocumentInserted(p); };
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say(...committed(TOP, 'nav-185', URL_185));
  await turns();
  w.old.wire.push(structuredClone(w.old.wire.at(-1)));
  w.take();
  await w.old.deliver();
  assert.equal(commits, 1);
  assert.deepEqual(w.client, ['navigationstarted nav-185', 'navigationcommitted nav-185']);
});

// The commit of the process that leaves reaches the parent when the parent has the next document already. It is the
// commit of its own document: the next one is still untold, and its navigation waits for its commit.
test('a late commit of the process replaced does not count the parent\'s new document as told', async () => {
  const w = await replaced();
  const toTheClient = [], requests = [];
  Object.assign(w.h, {
    _endWorkersBelow() {}, _forgetFramesBelow() {}, _announceHeldBackFramesBelow() {}, _payReady() {},
    _emitFrameKeyed: (name, payload) => toTheClient.push({ ...payload }),
    _tellNetworkEvent: (name, details) => requests.push(details.navigationId),
  });
  w.h._frameNavigations._emit = (name, payload) => { if (name === 'navigationcommitted') w.h._commitNow(payload); };
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say(...committed(TOP, 'nav-185', URL_185, 10));
  await turns();
  w.take();
  w.contexts.get(TOP).currentWindowGlobal = { isProcessRoot: true, innerWindowId: 11 };
  await w.old.deliver();
  assert.deepEqual(toTheClient.map(p => p.navigationId), ['nav-185']);
  assert.ok(!('innerWindowId' in toTheClient[0]), 'the client is not told which window global it was');
  assert.equal(w.h._toldDocuments().get(TOP), 10);
  w.h._handleNetworkEvent('Network.requestWillBeSent', { navigationId: 'nav-186' }, TOP);
  assert.deepEqual(requests, [], 'the request of the new document waits for its commit');
});

test('the content process says which window global every commit is of', () => {
  const anything = () => new Proxy(function () {}, {
    get: (_, key) => key === Symbol.toPrimitive ? () => '' : anything(), apply: () => anything(),
  });
  const scope = { Components: anything(), Cc: anything(), ChromeUtils: { importESModule: () => anything() } };
  const { PageAgent } = load('content/PageAgent.js', scope, ['PageAgent']);
  const said = [];
  const frame = {
    id: () => TOP, url: () => URL_185, name: () => '', lastCommittedNavigationId: () => 'nav-185',
    domWindow: () => ({ windowGlobalChild: { innerWindowId: 7 } }),
  };
  const agent = {
    _framesChannel: { emit: (name, payload) => said.push([name, payload.innerWindowId]) },
    _frameTree: { frames: () => [frame] },
    _reportExecutionContexts() {}, _reportFrame() {}, leaveCache() {}, _emitAllEvents() {},
  };
  PageAgent.prototype._onDocumentInserted.call(agent, frame, 'nav-185');
  PageAgent.prototype._onDocumentRestored.call(agent, frame);
  assert.deepEqual(said, [['frameDocumentInserted', 7], ['frameDocumentRestored', 7]]);
});

const URL_187 = 'https://a.test/187';

// A content process whose window global the parent knows, as every actor of Firefox does; `answers` is what the parent
// answered to it.
function documentProcess(label, innerWindowId, isInitialDocument = false) {
  const content = contentProcess(label);
  content.actor.manager = { innerWindowId, isInitialDocument };
  content.answers = [];
  const send = content.actor.sendAsyncMessage;
  content.actor.sendAsyncMessage = (name, message) => {
    if (message.responseId && !message.ack)
      content.answers.push(message.responseId);
    send(name, message);
  };
  return content;
}

// What the client is told, but the starts of the navigations.
const told = w => w.client.filter(line => !line.startsWith('navigationstarted'));

// The commit of the process that leaves is on its way, and the next one says the commit of its own document.
async function owing({ old = documentProcess('old', 10), next = documentProcess('next', 11), oldTells = false } = {}) {
  const w = await replaced(1, { old, next });
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say(...committed(TOP, 'nav-185', URL_185, 10));
  if (oldTells)
    await w.old.deliver();
  await turns();
  w.take();
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-186', URL_186);
  w.next.say(...committed(TOP, 'nav-186', URL_186, 11));
  await w.next.deliver();
  return w;
}

const BOTH = ['navigationcommitted nav-185', 'navigationcommitted nav-186'];

test('the document of the process replaced is told before the one of the next, that came first', async () => {
  const w = await owing();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  assert.deepEqual(told(w), BOTH);
});

test('a process replaced that owes its document and is destroyed lets the next one be heard', async () => {
  const w = await owing();
  w.old.wire.length = 0;
  assert.deepEqual(told(w), []);
  w.mux.unbindRoot(1, w.old.actor);
  await turns();
  assert.deepEqual(told(w), ['navigationcommitted nav-186']);
});

test('a process that had told its document holds nothing back', async () => {
  const w = await owing({ oldTells: true });
  assert.deepEqual(told(w), BOTH);
});

test('the initial about:blank is not waited for', async () => {
  const w = await owing({ old: documentProcess('old', 10, true) });
  assert.deepEqual(told(w), ['navigationcommitted nav-186']);
});

test('three processes in a row are heard in their order, and each one is answered itself', async () => {
  const w = await owing();
  const third = documentProcess('third', 12);
  let saidByNext = false;
  w.next.channel.connect('page').send('runtimeConsole', { text: 'of next' }).then(() => saidByNext = true);
  await w.next.deliver();
  w.mux.bindRoot(1, third.actor, { isMain: true });
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-187', URL_187);
  third.say(...committed(TOP, 'nav-187', URL_187, 12));
  await third.deliver();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  assert.deepEqual(told(w), [...BOTH, 'console of next', 'navigationcommitted nav-187'],
                   'the second has said its document: the third does not wait for its answer');
  await w.next.deliver();
  await third.deliver();
  assert.deepEqual(told(w), [...BOTH, 'console of next', 'navigationcommitted nav-187']);
  assert.equal(saidByNext, true);
  assert.deepEqual([w.old.answers.length, w.next.answers.length, third.answers.length], [1, 2, 1]);
});

test('what the next one answers stays behind what it had said, and waits with it', async () => {
  const w = await owing();
  const read = w.mux.connect('page').send('barrier', { frameId: TOP }).then(() => w.client.push('barrier answered'));
  await w.next.deliver();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  await read;
  assert.deepEqual(told(w), [...BOTH, 'barrier answered']);
});

test('a page disposed while the next one waits hears nothing more', async () => {
  const w = await owing();
  w.mux.endpointFor(1).channel.dispose();
  await w.old.deliver();
  assert.deepEqual(told(w), []);
  assert.equal(w.mux.departed(TOP), null);
});

test('a process bound again before it had left is served, and what waited goes out', async () => {
  const w = await owing();
  w.old.wire.length = 0;
  w.mux.bindRoot(1, w.old.actor, { isMain: true });
  await turns();
  assert.deepEqual(told(w), ['navigationcommitted nav-186']);
  w.old.say('page', 'runtimeConsole', { text: 'of the old again' });
  await w.old.deliver();
  await w.next.deliver();
  await w.old.deliver();
  assert.deepEqual(told(w), ['navigationcommitted nav-186', 'console of the old again']);
  assert.equal(w.mux.departed(TOP), null);
});

test('a command the process replaced had answered, still waiting, is not asked again of the next', async () => {
  const w = await owing();
  const third = documentProcess('third', 12);
  let done;
  const typed = w.mux.connect('page').send('insertText', { text: 'x' }).then(result => done = result);
  await w.next.deliver();
  assert.equal(done, undefined);
  w.mux.bindRoot(1, third.actor, { isMain: true });
  await third.deliver();
  assert.deepEqual(third.asked.filter(method => method === 'insertText'), []);
  assert.equal(done, undefined);
  await w.old.deliver();
  await typed;
  assert.equal(done.answeredBy, 'next');
  assert.deepEqual(w.next.asked.filter(method => method === 'insertText'), ['insertText']);
});

test('what a process said before it was destroyed goes out at its place, and what it had answered stays answered', async () => {
  const w = await owing();
  let answer;
  const read = w.mux.connect('page').send('barrier', { frameId: TOP }).then(result => answer = result);
  w.next.say('page', 'runtimeConsole', { text: 'of next' });
  w.next.say('page', 'pageBindingCalled', { name: 'of-next' });
  await w.next.deliver();
  const third = documentProcess('third', 12);
  w.mux.unbindRoot(1, w.next.actor);
  w.mux.bindRoot(1, third.actor, { isMain: true });
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-187', URL_187);
  third.say(...committed(TOP, 'nav-187', URL_187, 12));
  await third.deliver();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  await read;
  assert.equal(answer.answeredBy, 'next');
  assert.deepEqual(told(w), [...BOTH, 'console of next', 'binding of-next', 'navigationcommitted nav-187']);
});

test('a page disposed while an answer waits refuses its request', async () => {
  const w = await owing();
  const typed = w.mux.connect('page').send('insertText', { text: 'x' });
  await w.next.deliver();
  w.mux.endpointFor(1).channel.dispose();
  await assert.rejects(typed, /is disposed/);
});

test('a message that comes twice while it waits is handled once', async () => {
  const w = await owing();
  w.next.say('page', 'runtimeConsole', { text: 'once' });
  await turns();
  w.next.wire.push(structuredClone(w.next.wire.at(-1)));
  await w.next.deliver();
  await w.old.deliver();
  assert.deepEqual(told(w), [...BOTH, 'console once']);
});

test('a process replaced that has told its document is not waited for, though it never answers', async () => {
  const w = await replaced(1, { old: documentProcess('old', 10), next: documentProcess('next', 11) });
  w.old.behavior.barrier = never;
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say(...committed(TOP, 'nav-185', URL_185, 10));
  await turns();
  w.take();
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-186', URL_186);
  w.next.say(...committed(TOP, 'nav-186', URL_186, 11));
  await w.next.deliver();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  assert.deepEqual(told(w), BOTH);
  assert.notEqual(w.mux.departed(TOP), null, 'the process replaced has not left');
  w.next.say('page', 'runtimeConsole', { text: 'after' });
  await w.next.deliver();
  assert.deepEqual(told(w), [...BOTH, 'console after']);
});

test('the commit of a frame below does not pay what the process replaced owes', async () => {
  const w = await replaced(1, { old: documentProcess('old', 10), next: documentProcess('next', 11) });
  w.contexts.get(CHILD).currentWindowGlobal.isProcessRoot = false;
  w.old.behavior.barrier = never;
  w.h._frameNavigations.onDocumentRequest(CHILD, 'nav-184', URL_185);
  w.old.say(...committed(CHILD, 'nav-184', URL_185, 20));
  await turns();
  w.take();
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-186', URL_186);
  w.next.say(...committed(TOP, 'nav-186', URL_186, 11));
  await w.next.deliver();
  await w.old.deliver();
  assert.deepEqual(told(w), ['navigationcommitted nav-184']);
  w.mux.unbindRoot(1, w.old.actor);
  await turns();
  assert.deepEqual(told(w), ['navigationcommitted nav-184', 'navigationcommitted nav-186']);
});

test('a process replaced while its commit waits holds nothing back once it is told', async () => {
  const w = await owing();
  const third = documentProcess('third', 12);
  w.next.behavior.barrier = never;
  w.mux.bindRoot(1, third.actor, { isMain: true });
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-187', URL_187);
  third.say(...committed(TOP, 'nav-187', URL_187, 12));
  await third.deliver();
  assert.deepEqual(told(w), []);
  await w.old.deliver();
  assert.deepEqual(told(w), [...BOTH, 'navigationcommitted nav-187']);
});

test('an acknowledgement of the process replaced is not its answer to the last question', async () => {
  const w = await replaced();
  w.old.behavior.barrier = never;
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-185', URL_185);
  w.old.say(...committed(TOP, 'nav-185', URL_185));
  await turns();
  w.take();
  await w.old.deliver();
  // The process numbers its requests from one and so does the parent: what it acknowledges has the number of the last
  // question, the first the parent asks it.
  assert.deepEqual(w.old.delivered.filter(data => data.ack === 'RESPONSE_ACK').map(data => data.responseId), [1]);
  assert.notEqual(w.mux.departed(TOP), null, 'the process replaced has not left');
  w.h._frameNavigations.onDocumentRequest(TOP, 'nav-186', URL_186);
  w.old.say(...committed(TOP, 'nav-186', URL_186));
  await w.old.deliver();
  assert.deepEqual(w.client.filter(line => !line.startsWith('navigationstarted')),
                   ['navigationcommitted nav-185', 'navigationcommitted nav-186'], 'what it still says is heard');
});
