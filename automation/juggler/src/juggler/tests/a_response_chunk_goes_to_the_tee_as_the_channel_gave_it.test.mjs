// What NetworkRequest.onDataAvailable does with a chunk of a response body: it hands the stream of the CHANNEL, as it is, to the tee of
// the copy (juggler/bodytee), and the tee hands it on to the listener the channel had. The JavaScript of the parent process reads no byte
// of it, copies none, and writes none: the copy is Mozilla's stream listener tee writing on the queue of the engine.
//
// The bytes were read here into an ArrayBuffer, put back into a storage stream (the listener got that one, not the channel's) and
// written by one IOUtils call per chunk: on a script of 1 MiB, +21 ms on `responseEnd - responseStart`, which a page measures. A site
// that sees its bytes later than in a retail Firefox sees the difference.
//
//   a  one chunk: the tee gets the very stream the channel gave, the original listener gets it through the tee, the product reads none of it
//   b  many chunks: one copy for the response, every chunk goes through its tee, in order, with its offset and count
//   c  over the cap of one response: the stream goes straight to the listener of the channel, the tee gets no more, the copy is given up
//   d  a listener that throws takes nothing from the next chunks, and its exception goes back to the channel as it is, as
//      without Juggler (nsInputStreamPump::OnStateTransfer cancels the channel with it)
//   e  a copy that cannot be opened (no service, no queue): the stream goes straight to the listener and the body is answered as evicted
//   f  a tee that fails before it reaches the listener of the channel (the tee of the stream cannot be made): the page still gets every
//      byte of every chunk, the chunk the tee lost included, and the body is answered as evicted
//   g  a listener that throws through the tee: the chunk reached it once, and is not given again; the body is kept
//   h  a failed start, chunk or stop of the listener reaches the channel with its own nsresult, on the road of the tee and
//      on the straight one, and the request still ends, once
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import { buildWorld } from './_engine.mjs';

const world = buildWorld();
const { engine, registry, Services, PageNetwork, io, bodyTee } = world;

const settle = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

// What a module evaluated in another context answers has that context's prototypes: compared as plain data.
const plain = value => JSON.parse(JSON.stringify(value));

const targets = [];

async function newPage(label) {
  const context = registry.createBrowserContext(false);
  const window = await engine.openWindow();
  const tab = window.gBrowser.openTab(context.userContextId, browser => {
    const content = engine.newContent(browser.browsingContext, label);
    registry.onActorCreated(content.actor, browser.browsingContext.browserId, browser.browsingContext.id);
  });
  const browsingContext = tab.linkedBrowser.browsingContext;
  const target = registry.targetForBrowserId(browsingContext.browserId);
  if (!target)
    throw new Error(`no PageTarget for browser ${browsingContext.browserId} after TabOpen`);
  targets.push(target);
  await settle(5);
  return { context, browsingContext, target, pageNetwork: PageNetwork.forPageTarget(target) };
}

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
  await settle();
  await io.whenIdle();
});

// The stream of a channel: the product must not read it. A read counts for the product unless the tee is the one reading.
function channelStream(data) {
  const stream = { productReads: 0, length: data.length };
  Object.defineProperty(stream, 'data', {
    get() {
      if (!bodyTee.reading)
        stream.productReads++;
      return data;
    },
  });
  return stream;
}

// One request of the page, started: `push(stream, count)` is one onDataAvailable of the channel, `stop()` its stop.
// What an XPCOM method throws: an exception that carries its nsresult, which XPConnect hands to the C++ caller.
const failure = result => Object.assign(new Error(`nsresult ${result.toString(16)}`), { result });
const NS_ERROR_INVALID_CONTENT_ENCODING = 0x804b001b;

// The listener of the page records what it is given (the stream itself, never its bytes) and may be told to throw.
function open(page, name, { throwOn, failStart, failStop } = {}) {
  const seen = [];
  const raised = [];
  const fail = () => {
    raised.push(failure(NS_ERROR_INVALID_CONTENT_ENCODING));
    throw raised.at(-1);
  };
  const listener = {
    onStartRequest() {
      if (failStart)
        fail();
    },
    onDataAvailable(request, stream, offset, count) {
      seen.push({ request, stream, offset, count });
      if (throwOn === seen.length)
        fail();
    },
    onStopRequest() {
      if (failStop)
        fail();
    },
  };
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener,
  });
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  engine.offerToInterceptController(channel);
  const thrown = [];
  try {
    channel.listener.onStartRequest(channel);
  } catch (e) {
    thrown.push(e);
  }
  return {
    channel, seen, thrown, raised,
    requestId: String(channel.channelId),
    push(stream, count, offset = 0) {
      try {
        channel.listener.onDataAvailable(channel, stream, offset, count);
      } catch (e) {
        thrown.push(e);
      }
    },
    stop(status = 0) {
      try {
        channel.listener.onStopRequest(channel, status);
      } catch (e) {
        thrown.push(e);
      }
    },
  };
}

const copyOf = request => bodyTee.opened.filter(handle => handle.copy.path.endsWith(request.requestId));

test('a: the tee gets the stream the channel gave, the listener gets it through the tee, and the product reads none of it', async () => {
  const page = await newPage('a');
  const request = open(page, 'one-chunk');
  const stream = channelStream('0123456789');
  request.push(stream, 10, 7);
  assert.deepEqual(request.thrown, [], 'the chunk is delivered without an error');

  const copies = copyOf(request);
  assert.equal(copies.length, 1, 'one copy is opened for the response');
  const { received } = copies[0].copy;
  assert.equal(received.length, 1, 'the tee of the copy is given the chunk');
  assert.equal(received[0].stream, stream, 'the tee is given the stream of the channel itself, not a copy of it');
  assert.equal(received[0].request, request.channel);
  assert.equal(received[0].offset, 7);
  assert.equal(received[0].count, 10);

  assert.equal(request.seen.length, 1, 'the listener of the page gets the chunk');
  assert.equal(request.seen[0].stream, stream, 'and gets the stream of the channel, not one the product made');
  assert.equal(request.seen[0].request, request.channel);
  assert.equal(request.seen[0].offset, 7);
  assert.equal(request.seen[0].count, 10);

  assert.equal(stream.productReads, 0, 'the product reads no byte of the stream');
  request.stop();
  await io.whenIdle();
});

test('b: every chunk of a response goes through the tee of one copy, in order', async () => {
  const page = await newPage('b');
  const request = open(page, 'many-chunks');
  const streams = Array.from({ length: 25 }, (_, i) => channelStream(String.fromCharCode(65 + (i % 26)).repeat(100 + i)));
  let offset = 0;
  streams.forEach((stream, i) => {
    request.push(stream, 100 + i, offset);
    offset += 100 + i;
  });
  assert.deepEqual(request.thrown, []);
  const copies = copyOf(request);
  assert.equal(copies.length, 1, 'one copy for the whole response');
  const { received } = copies[0].copy;
  assert.deepEqual(received.map(chunk => chunk.stream), streams, 'the tee got the streams of the channel, in the order they came');
  assert.deepEqual(request.seen.map(chunk => chunk.stream), streams, 'and so did the listener of the page');
  assert.deepEqual(received.map(chunk => chunk.count), streams.map((_, i) => 100 + i));
  assert.ok(streams.every(stream => stream.productReads === 0), 'the product read none of them');
  request.stop();
  await io.whenIdle();
  assert.equal((await page.pageNetwork.getResponseBody(request.requestId)).base64body,
      Buffer.from(streams.map((_, i) => String.fromCharCode(65 + (i % 26)).repeat(100 + i)).join(''), 'latin1').toString('base64'),
      'what the tee wrote is the body');
});

test('c: over the cap of a response the stream goes straight to the listener and the copy is given up', async () => {
  const page = await newPage('c');
  const Storage = page.pageNetwork._responseStorage.constructor;
  page.pageNetwork._responseStorage = new Storage(1000, 100, 100);   // 1000 bytes for the tab, 100 for one response
  const request = open(page, 'over-the-cap');
  const first = channelStream('a'.repeat(60));
  const second = channelStream('b'.repeat(60));     // 120 > 100
  const third = channelStream('c'.repeat(10));
  request.push(first, 60);
  request.push(second, 60, 60);
  request.push(third, 10, 120);
  assert.deepEqual(request.thrown, []);

  assert.deepEqual(request.seen.map(chunk => chunk.stream), [first, second, third],
      'the listener gets the three streams of the channel, the ones over the cap straight');
  const copies = copyOf(request);
  assert.equal(copies.length, 1);
  assert.deepEqual(copies[0].copy.received.map(chunk => chunk.stream), [first],
      'the tee got the chunk under the cap and none after it');
  assert.equal(copies[0].copy.stopped, true, 'the copy was given up when the response passed the cap');
  assert.equal(copies[0].listener, null, 'and its tee is not handed out any more');
  assert.ok([first, second, third].every(stream => stream.productReads === 0), 'the product read none of them');

  request.stop();
  await io.whenIdle();
  assert.deepEqual(plain(await page.pageNetwork.getResponseBody(request.requestId)), { base64body: '', evicted: true });
});

test('d: a listener that throws takes nothing from the next chunks', async () => {
  const page = await newPage('d');
  const request = open(page, 'throws', { throwOn: 2 });
  const streams = ['one', 'two', 'three', 'four'].map(channelStream);
  streams.forEach((stream, i) => request.push(stream, stream.length, i * 5));
  assert.equal(request.thrown.length, 1, 'the exception of the listener goes back to the channel');
  assert.equal(request.thrown[0], request.raised[0], 'the very one, with its nsresult');
  assert.deepEqual(request.seen.map(chunk => chunk.stream), streams, 'every chunk reached the listener, the one that threw included');
  assert.deepEqual(copyOf(request)[0].copy.received.map(chunk => chunk.stream), streams, 'and went through the tee');
  request.stop();
  await io.whenIdle();
});

test('e: a copy that cannot be opened: the stream goes straight to the listener and the body is answered as evicted', async () => {
  const page = await newPage('e');
  const open_ = bodyTee.open;
  bodyTee.open = () => { throw new Error('NS_ERROR_NOT_AVAILABLE'); };
  try {
    const request = open(page, 'no-copy');
    const streams = ['one', 'two', 'three'].map(channelStream);
    streams.forEach((stream, i) => request.push(stream, stream.length, i * 5));
    assert.deepEqual(request.thrown, []);
    assert.deepEqual(request.seen.map(chunk => chunk.stream), streams, 'every stream of the channel reached the listener');
    assert.ok(streams.every(stream => stream.productReads === 0), 'the product read none of them');
    request.stop();
    await io.whenIdle();
    assert.deepEqual(plain(await page.pageNetwork.getResponseBody(request.requestId)), { base64body: '', evicted: true });
  } finally {
    bodyTee.open = open_;
  }
});

test('f: a tee that fails before the listener: the page gets every chunk all the same, and the body is answered as evicted', async () => {
  const page = await newPage('f');
  const request = open(page, 'tee-fails');
  const streams = ['one', 'two', 'three', 'four'].map(channelStream);
  bodyTee.hooks.beforeListener = (_request, stream) => {
    if (stream === streams[1])
      throw new Error('NS_ERROR_FAILURE');
  };
  try {
    streams.forEach((stream, i) => request.push(stream, stream.length, i * 5));
  } finally {
    delete bodyTee.hooks.beforeListener;
  }
  assert.deepEqual(request.thrown, [], 'the failure of the tee is taken, never the delivery');
  assert.deepEqual(request.seen.map(chunk => chunk.stream), streams, 'every chunk reached the listener of the page, once, in order');
  assert.deepEqual(request.seen.map(chunk => [chunk.request, chunk.offset, chunk.count]),
      streams.map((stream, i) => [request.channel, i * 5, stream.length]), 'with the request, the offset and the count the channel gave');
  assert.ok(streams.every(stream => stream.productReads === 0), 'the product read none of them');
  assert.equal(copyOf(request)[0].copy.stopped, true, 'the copy was given up');
  request.stop();
  await io.whenIdle();
  assert.deepEqual(plain(await page.pageNetwork.getResponseBody(request.requestId)), { base64body: '', evicted: true });
});

test('g: a listener that throws through the tee gets the chunk once, never twice, and the body is kept', async () => {
  const page = await newPage('g');
  const request = open(page, 'listener-throws', { throwOn: 2 });
  const streams = ['one', 'two', 'three'].map(channelStream);
  streams.forEach((stream, i) => request.push(stream, stream.length, i * 5));
  assert.equal(request.thrown.length, 1);
  assert.equal(request.thrown[0], request.raised[0], 'the failure of the listener reaches the channel');
  assert.deepEqual(request.seen.map(chunk => chunk.stream), streams, 'each chunk reached the listener exactly once, the one that threw included');
  assert.equal(copyOf(request)[0].copy.stopped, false, 'the copy is not given up');
  request.stop();
  await io.whenIdle();
  assert.equal((await page.pageNetwork.getResponseBody(request.requestId)).base64body,
      Buffer.from('onetwothree', 'latin1').toString('base64'), 'the whole body is kept');
});

// The events the client gets for the end of a request.
function endsOf(page, request) {
  const ends = [];
  for (const name of [PageNetwork.Events.RequestFinished, PageNetwork.Events.RequestFailed]) {
    page.pageNetwork.on(name, (_, payload) => {
      if (payload.requestId === request.requestId)
        ends.push(name);
    });
  }
  return ends;
}

for (const [road, over] of [['through the tee', false], ['straight to the listener', true]]) {
  test(`h: a failed chunk reaches the channel and the request ends once, ${road}`, async () => {
    const page = await newPage(`h-${over}`);
    if (over) {
      const Storage = page.pageNetwork._responseStorage.constructor;
      page.pageNetwork._responseStorage = new Storage(1000, 1, 1);
    }
    const request = open(page, `failed-chunk-${over}`, { throwOn: 1 });
    const ends = endsOf(page, request);
    request.push(channelStream('abc'), 3);
    assert.equal(request.thrown.length, 1);
    assert.equal(request.thrown[0].result, NS_ERROR_INVALID_CONTENT_ENCODING);
    request.stop(request.thrown[0].result);
    assert.deepEqual(ends, [PageNetwork.Events.RequestFailed]);
    await io.whenIdle();
  });
}

test('h: a failed start reaches the channel, and the request ends once', async () => {
  const page = await newPage('h-start');
  const request = open(page, 'failed-start', { failStart: true });
  const ends = endsOf(page, request);
  assert.equal(request.thrown.length, 1);
  assert.equal(request.thrown[0], request.raised[0]);
  request.stop(request.thrown[0].result);
  assert.deepEqual(ends, [PageNetwork.Events.RequestFailed]);
  await io.whenIdle();
});

test('h: a failed stop reaches the channel after the end was said, once', async () => {
  const page = await newPage('h-stop');
  const request = open(page, 'failed-stop', { failStop: true });
  const ends = endsOf(page, request);
  request.stop();
  assert.equal(request.thrown.length, 1);
  assert.equal(request.thrown[0], request.raised[0]);
  assert.deepEqual(ends, [PageNetwork.Events.RequestFinished]);
  await io.whenIdle();
});
