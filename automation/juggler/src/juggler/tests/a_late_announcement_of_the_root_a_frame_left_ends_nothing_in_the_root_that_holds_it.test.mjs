// What the process a frame left says late does not end what the process that holds the frame says.
//
// A page of site A inserts an <iframe> of site B and keeps its main thread busy. The about:blank of the iframe starts in
// the process of A, which announces its contexts; the frame goes to the process of B, which announces its own. What a root
// announced between two actors stays in its buffer until the thread of that process takes READY: with the thread of A busy,
// the announcements of the about:blank reach the parent AFTER the ones of B. The order of arrival then says A holds the
// frame, the contexts of B end, and the client keeps the dead worlds of the about:blank: `evaluate` in the frame fails or
// never answers.
//
// The root that holds the frame is read from the parent (the window global of the frame's browsing context, the one the
// parent has committed), not from the order the channels delivered in. An announcement of another root is an old one: it
// is not kept, not forwarded, it ends nothing, and its end is not forwarded either. While the parent does not know the root
// (no window global yet) the order of arrival decides, as before.
//
// Loaded the way a_frame_known_from_a_root_ends_the_contexts_the_frame_has_in_the_other_roots.test.mjs loads the mux, with
// the real SimpleChannel. No browser.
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

const { SimpleChannel } = load('SimpleChannel.js', { dump: () => {} }, ['SimpleChannel']);
const { ContentMux } = load('ContentMux.js', {}, ['ContentMux']);

const MAIN = 1;   // the root of site A: the top page
const OTHER = 2;  // the root of site B: the iframe `fb`, once it is in its own process

const plain = x => JSON.parse(JSON.stringify(x));
const settle = async (n = 6) => {
  for (let i = 0; i < n; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

function startContent(label) {
  const channel = new SimpleChannel('content-' + label, 'process-x');
  const content = {label, channel};
  const actor = {
    browsingContext: null,
    actorName: 'JugglerFrame',
    receiveMessage() {},
    sendAsyncMessage(name, obj) {
      queueMicrotask(() => channel._onMessage(structuredClone(obj)));
    },
  };
  channel.setTransport({
    sendMessage: obj => actor.receiveMessage({data: structuredClone(obj)}),
    dispose() {},
  });
  content.actor = actor;
  const page = channel.connect('page');
  const frames = channel.connect('frames');
  content.context = (executionContextId, frameId, name = '') =>
    page.send('runtimeExecutionContextCreated', {executionContextId, auxData: {frameId, name}});
  content.contextEnds = executionContextId => page.send('runtimeExecutionContextDestroyed', {executionContextId});
  content.frameKnown = frameId => frames.send('frameKnown', {frameId, url: 'about:blank', name: ''});
  return content;
}

// The parent's view of the frame `fb`: its browsing context is OTHER, a child of the top; whether its window global is the
// root of a process (the frame is in a process of its own), is a local one (it is in the process of the top) or is not
// there yet decides frameRootOf, as the parent reads it.
function world() {
  const top = {id: MAIN, parent: null, currentWindowGlobal: {isProcessRoot: true}};
  const fb = {id: OTHER, parent: top, currentWindowGlobal: null};
  const bcs = new Map([['fb', fb]]);
  const pageTarget = {
    linkedBrowser: () => ({browsingContext: {id: MAIN}}),
    frameIdToBrowsingContext: id => bcs.get(id),
  };
  const mux = new ContentMux({pageTarget, name: 'page', uid: 'parent', createChannel: (name, uid) => new SimpleChannel(name, uid)});
  const events = [];
  const record = name => (payload, meta) => { events.push({name, payload: plain(payload), rootId: meta.rootId}); };
  mux.register('page', {
    runtimeExecutionContextCreated: record('runtimeExecutionContextCreated'),
    runtimeExecutionContextDestroyed: record('runtimeExecutionContextDestroyed'),
    runtimeExecutionContextsCleared: record('runtimeExecutionContextsCleared'),
    pageWorkerCreated: record('pageWorkerCreated'),
    pageWorkerDestroyed: record('pageWorkerDestroyed'),
  });
  mux.register('frames', {frameKnown: record('frameKnown')});
  return {
    mux, events,
    frameIsInItsOwnProcess: () => { fb.currentWindowGlobal = {isProcessRoot: true}; },
    frameIsInTheProcessOfTheTop: () => { fb.currentWindowGlobal = {isProcessRoot: false}; },
    frameHasNoWindowGlobal: () => { fb.currentWindowGlobal = null; },
    async root(rootId, {isMain = false} = {}) {
      const content = startContent('root' + rootId);
      mux.bindRoot(rootId, content.actor, {isMain});
      await settle(3);
      return content;
    },
  };
}

const brief = events => events.map(e => [e.name, e.payload.executionContextId ?? e.payload.frameId, e.rootId]);

test('a: the contexts the process a frame left announces late are not kept, not forwarded, and their end is not forwarded', async () => {
  const w = world();
  const a = await w.root(MAIN, {isMain: true});
  const b = await w.root(OTHER);
  w.frameIsInItsOwnProcess();

  await b.context(10, 'fb');
  await b.context(11, 'fb', 'world');
  w.events.length = 0;

  // The busy thread of A takes READY: the announcements of the about:blank come now, after the ones of B.
  await a.context(5, 'fb');
  await a.context(6, 'fb', 'world');
  assert.deepEqual(brief(w.events), [], 'the client is told nothing: the contexts of B are not ended, those of A are not created');
  assert.equal(w.mux.contextRoot(10), OTHER);
  assert.equal(w.mux.contextRoot(11), OTHER);
  assert.throws(() => w.mux.contextRoot(5), /Failed to find execution context/);
  assert.throws(() => w.mux.contextRoot(6), /Failed to find execution context/);

  // A later destroys them (the about:blank goes), whatever root the parent reads for the frame at that moment.
  w.frameIsInTheProcessOfTheTop();
  await a.contextEnds(5);
  await a.contextEnds(6);
  assert.deepEqual(brief(w.events), [], 'the end of a context that was never told is not told');
  assert.equal(w.mux.contextRoot(10), OTHER);

  // What B ends goes on being forwarded, and an id of A that came back is not mistaken for a stale one.
  w.frameIsInItsOwnProcess();
  await b.contextEnds(10);
  assert.deepEqual(brief(w.events), [['runtimeExecutionContextDestroyed', 10, OTHER]]);
});

test('b: while the parent does not know the root of the frame, the last root that announces ends the others', async () => {
  const w = world();
  const a = await w.root(MAIN, {isMain: true});
  const b = await w.root(OTHER);
  w.frameHasNoWindowGlobal();

  await a.context(5, 'fb');
  w.events.length = 0;
  await b.context(10, 'fb');
  assert.deepEqual(brief(w.events), [
    ['runtimeExecutionContextDestroyed', 5, MAIN],
    ['runtimeExecutionContextCreated', 10, OTHER],
  ]);

  w.events.length = 0;
  await a.context(6, 'fb');
  assert.deepEqual(brief(w.events), [
    ['runtimeExecutionContextDestroyed', 10, OTHER],
    ['runtimeExecutionContextCreated', 6, MAIN],
  ], 'as before: the order of arrival decides when the parent does not know');
  assert.equal(w.mux.contextRoot(6), MAIN);
});

test('c: in the normal order the contexts of the root the frame left end and those of the root that holds it stay', async () => {
  const w = world();
  const a = await w.root(MAIN, {isMain: true});
  const b = await w.root(OTHER);
  w.frameIsInTheProcessOfTheTop();

  await a.context(5, 'fb');
  await a.context(6, 'fb', 'world');
  assert.deepEqual(brief(w.events), [
    ['runtimeExecutionContextCreated', 5, MAIN],
    ['runtimeExecutionContextCreated', 6, MAIN],
  ]);

  w.events.length = 0;
  w.frameIsInItsOwnProcess();
  await b.context(10, 'fb');
  assert.deepEqual(brief(w.events), [
    ['runtimeExecutionContextDestroyed', 5, MAIN],
    ['runtimeExecutionContextDestroyed', 6, MAIN],
    ['runtimeExecutionContextCreated', 10, OTHER],
  ]);
  assert.equal(w.mux.contextRoot(10), OTHER);
  assert.throws(() => w.mux.contextRoot(5), /Failed to find execution context/);
});

test('d: a frameKnown from a root the frame left ends no context of the root that holds it, and is forwarded', async () => {
  const w = world();
  const a = await w.root(MAIN, {isMain: true});
  const b = await w.root(OTHER);
  w.frameIsInItsOwnProcess();

  await b.context(10, 'fb');
  await b.context(11, 'fb', 'world');
  w.events.length = 0;

  await a.frameKnown('fb');
  assert.deepEqual(brief(w.events), [['frameKnown', 'fb', MAIN]]);
  assert.equal(w.mux.contextRoot(10), OTHER);
  assert.equal(w.mux.contextRoot(11), OTHER);

  // The root that holds the frame, saying it is known, still ends the contexts of the others.
  await a.context(5, 'fb');
  w.frameIsInTheProcessOfTheTop();
  await a.context(7, 'fb');
  w.events.length = 0;
  w.frameIsInItsOwnProcess();
  await b.frameKnown('fb');
  assert.deepEqual(brief(w.events), [
    ['runtimeExecutionContextDestroyed', 7, MAIN],
    ['frameKnown', 'fb', OTHER],
  ]);
});
