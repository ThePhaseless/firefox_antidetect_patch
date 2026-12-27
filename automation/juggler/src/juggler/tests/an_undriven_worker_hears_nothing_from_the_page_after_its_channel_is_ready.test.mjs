// What the page's content process sends INTO a worker once the worker's channel is ready.
//
// The worker's events (console, execution contexts) went to the content end as requests, and the content end answered
// each one (a RESPONSE_ACK, a response), and it answered the worker's READY with a READY_ACK. Each of those answers is
// a message posted to the worker's debugger, which the worker loop runs ahead of the page's own tasks: it delayed the
// worker's own work (the first commit of an OffscreenCanvas). Now the worker's end does not announce itself and says its
// events as one-way notifications: after the READY that makes it ready, nothing reaches an undriven worker.
//
// The real WorkerMain.js and SimpleChannel.js run in a vm context with a stub Runtime and Debugger. The content end is
// built as FrameTree.js `Worker` builds it, and its transport is a FIFO that delivers by turns of the event loop.
//
// Run: node --test juggler/tests/

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { settle, until } from './_turns.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const CHANNEL_SOURCE = fs.readFileSync(path.join(HERE, '..', 'SimpleChannel.js'), 'utf8');
const WORKER_MAIN_SOURCE = fs.readFileSync(path.join(HERE, '..', 'content', 'WorkerMain.js'), 'utf8');

// One evaluation per process, as Services.scriptloader.loadSubScript does.
function loadIntoProcess() {
  const scope = {
    dump: () => {},
    ChromeUtils: { importESModule: () => ({ setTimeout }) },
  };
  vm.createContext(scope);
  vm.runInContext(CHANNEL_SOURCE, scope);
  return scope.SimpleChannel;
}

function kindOf(message) {
  if (message.ack)
    return message.ack;
  if (message.notification)
    return 'notification';
  if (message.responseId)
    return 'response';
  if (message.requestId)
    return 'request';
  return 'unknown';
}

// A worker with its debugger, and the content end that drives it. `scripts` is what `Debugger.findScripts` finds when
// WorkerMain.js compiles: none, until the worker's script runs.
function startWorker({ scripts = [] } = {}) {
  const world = {
    scripts,
    evaluateResult: undefined,
    runtime: null,
    debuggers: [],
    warnings: [],
    // Every message delivered INTO the worker, in order, and every one the worker posted to the page.
    intoWorker: [],
    fromWorker: [],
    // What the content end's 'runtime' handlers were called with, as WorkerData registers them.
    calls: [],
  };

  const workerListeners = [];
  let nextContextId = 0;
  const listeners = () => {
    const set = new Set();
    const subscribe = fn => {
      set.add(fn);
      return () => set.delete(fn);
    };
    subscribe.fire = value => { for (const fn of [...set]) fn(value); };
    return subscribe;
  };

  class StubRuntime {
    constructor(isWorker) {
      assert.equal(isWorker, true);
      this.events = {
        onConsoleMessage: listeners(),
        onExecutionContextCreated: listeners(),
        onExecutionContextDestroyed: listeners(),
      };
      this._contexts = [];
      this.evaluated = [];
      world.runtime = this;
    }
    executionContexts() {
      return [...this._contexts];
    }
    createExecutionContext(domWindow, contextGlobal, auxData) {
      const id = `ctx-${++nextContextId}`;
      const context = { id: () => id, auxData: () => auxData };
      this._contexts.push(context);
      this.events.onExecutionContextCreated.fire(context);
      return context;
    }
    fireConsole(message) {
      this.events.onConsoleMessage.fire(message);
    }
    destroyContext(context) {
      this._contexts = this._contexts.filter(c => c !== context);
      this.events.onExecutionContextDestroyed.fire(context);
    }
    async evaluate(options) {
      this.evaluated.push(options);
      return world.evaluateResult;
    }
    async callFunction() {}
    async getObjectProperties() {}
    async disposeObject() {}
  }

  class StubDebugger {
    constructor(global) {
      this.global = global;
      this.onNewScript = undefined;
      this.removed = 0;
      world.debuggers.push(this);
    }
    findScripts() {
      return world.scripts;
    }
    removeAllDebuggees() {
      this.removed++;
    }
  }

  // The worker's global scope.
  const scope = {
    global: {},
    Debugger: StubDebugger,
    dump: line => { world.warnings.push(line); },
    addEventListener: (type, listener) => {
      if (type === 'message')
        workerListeners.push(listener);
    },
    removeEventListener: (type, listener) => {
      const index = workerListeners.indexOf(listener);
      if (type === 'message' && index !== -1)
        workerListeners.splice(index, 1);
    },
    postMessage: text => {
      const message = JSON.parse(text);
      world.fromWorker.push(message);
      setImmediate(() => world.contentEnd._onMessage(message));
    },
    loadSubScript: url => {
      if (url.endsWith('/SimpleChannel.js'))
        vm.runInContext(CHANNEL_SOURCE, scope);
      else if (url.endsWith('/Runtime.js'))
        scope.Runtime = StubRuntime;
      else
        throw new Error('unexpected subscript ' + url);
    },
  };
  vm.createContext(scope);
  world.scope = scope;
  world.workerChannelIsReady = () => vm.runInContext('channel.isReady()', scope);

  // The debugger runs WorkerMain.js first: `workerDebugger.initialize`.
  vm.runInContext(WORKER_MAIN_SOURCE, scope);

  // The content end, as FrameTree.js `Worker` makes it. What it posts is a debugger runnable of the worker, run in the
  // order it was posted: a FIFO. Its READY is posted right after `initialize`, so it runs after the script that listens
  // for it.
  const Content = loadIntoProcess();
  const contentEnd = new Content('content::worker[w1]', 'worker-w1');
  world.contentEnd = contentEnd;
  contentEnd.register('runtime', {
    runtimeConsole: message => { world.calls.push(['runtimeConsole', message]); },
    runtimeExecutionContextCreated: params => { world.calls.push(['runtimeExecutionContextCreated', params]); },
    runtimeExecutionContextDestroyed: params => { world.calls.push(['runtimeExecutionContextDestroyed', params]); },
  });
  const queue = [];
  contentEnd.setTransport({
    sendMessage: obj => {
      queue.push(JSON.stringify(obj));
      setImmediate(() => {
        const text = queue.shift();
        const message = JSON.parse(text);
        world.intoWorker.push({ kind: kindOf(message), message });
        for (const listener of [...workerListeners])
          listener({ data: text });
      });
    },
    dispose: () => {},
  });
  return world;
}

const kindsIntoWorker = world => world.intoWorker.map(entry => entry.kind);

test('an undriven worker hears nothing from the page once its channel is ready', async () => {
  const world = startWorker();
  // The READY of the page's end reaches the worker, and the worker is ready.
  await until('the READY reaches the worker', () => world.intoWorker.length >= 1 && world.workerChannelIsReady());

  // The worker's script runs: its context is created, it logs, the context goes away.
  const dbg = world.debuggers[0];
  assert.equal(typeof dbg.onNewScript, 'function');
  dbg.onNewScript({});
  const [context] = world.runtime.executionContexts();
  world.runtime.fireConsole({ type: 'log', args: ['hello'] });
  world.runtime.destroyContext(context);
  await settle();

  assert.deepEqual(world.calls.map(([name]) => name), [
    'runtimeExecutionContextCreated',
    'runtimeConsole',
    'runtimeExecutionContextDestroyed',
  ]);
  assert.deepEqual(kindsIntoWorker(world), ['READY']);
  assert.equal(world.fromWorker.some(message => message.ack === 'READY'), false,
    'the worker must not announce itself: ' + JSON.stringify(world.fromWorker));
});

test('what the worker says before the page\'s READY reaches it is heard once, in order', async () => {
  // The worker's script has run when WorkerMain.js compiles: its context is created at load.
  const world = startWorker({ scripts: [{}] });
  assert.equal(world.runtime.executionContexts().length, 1);
  // The page's READY has not been delivered yet (it runs on a later turn).
  assert.equal(world.intoWorker.length, 0);
  world.runtime.fireConsole({ type: 'log', args: ['early'] });

  await until('the READY reaches the worker', () => world.intoWorker.length >= 1 && world.workerChannelIsReady());
  await settle();

  assert.deepEqual(world.calls.map(([name]) => name), [
    'runtimeExecutionContextCreated',
    'runtimeConsole',
  ]);
  assert.equal(world.calls[0][1].executionContextId, 'ctx-1');
  assert.deepEqual(world.calls[1][1], { type: 'log', args: ['early'] });
  assert.deepEqual(kindsIntoWorker(world), ['READY']);
});

test('a worker the client drives still answers', async () => {
  const world = startWorker({ scripts: [{}] });
  world.evaluateResult = { result: { value: 42 } };
  await until('the content end is ready', () => world.contentEnd.isReady());

  const answer = await world.contentEnd.connect('runtime').send('evaluate', { expression: '6 * 7' });
  assert.deepEqual(answer, { result: { value: 42 } });
  assert.equal(world.runtime.evaluated.length, 1);
  // (parsed inside the worker's realm: compared as JSON)
  assert.equal(JSON.stringify(world.runtime.evaluated[0]), JSON.stringify({ expression: '6 * 7' }));
  // The request and the RESPONSE_ACK go into the worker here: that is the client driving it.
  await settle();
  assert.ok(kindsIntoWorker(world).includes('request'));
});

test('a channel that announces itself still answers an emit', async () => {
  const Parent = loadIntoProcess();
  const Content = loadIntoProcess();
  const parent = new Parent('browser::page[1]', 'target-1');
  const content = new Content('', 'process-1');
  const seen = [];
  const sent = [];
  parent.register('page', { event: value => { seen.push(value); } });

  const deliver = (from, to) => message => {
    sent.push({ from, kind: kindOf(message) });
    const copy = JSON.parse(JSON.stringify(message));
    setImmediate(() => to._onMessage(copy));
  };
  parent.setTransport({ sendMessage: deliver('parent', content), dispose: () => {} });
  content.setTransport({ sendMessage: deliver('content', parent), dispose: () => {} });

  content.connect('page').emit('event', 'one');
  await until('both ends are ready', () => parent.isReady() && content.isReady());
  await until('the event arrives', () => seen.length === 1);
  await settle();

  assert.deepEqual(seen, ['one']);
  assert.ok(sent.some(entry => entry.from === 'parent' && entry.kind === 'response'),
    'the parent answers the emit: ' + JSON.stringify(sent));
  assert.ok(sent.some(entry => entry.from === 'content' && entry.kind === 'RESPONSE_ACK'));
  assert.ok(sent.some(entry => entry.from === 'parent' && entry.kind === 'READY_ACK') ||
            sent.some(entry => entry.from === 'content' && entry.kind === 'READY_ACK'));
});
