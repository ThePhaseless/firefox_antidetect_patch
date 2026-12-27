// What Network.getResponseBody answers for a body whose copy could not be kept: "evicted", never an error and never an
// empty body.
//
// The client asks for the body of a response; the copy of it is a file in the profile. When the disk refuses the folder or the
// write (full, removed), when the file is gone by the time it is read, or when the copy could not even be started (a throw
// while the bytes arrive), the browser no longer holds that body, and the answer is the one of any body it no longer holds:
// {base64body: '', evicted: true}. The page is not concerned: every byte reaches it in order and the request ends. The size
// of the entry counts as the body held in memory would, so what the other entries lose to the cap of the page is unchanged.
//
//   a  the write is refused               b  the folder is refused
//   c  the file is removed from outside   d  the profile folder cannot be named while the response arrives
//   e  the same response on a disk that works: the exact body, and the same size counted as in a
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { buildWorld } from './_engine.mjs';

const world = buildWorld();
const { engine, registry, Services, PageNetwork, io } = world;

const settle = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

const plain = value => JSON.parse(JSON.stringify(value));
const EVICTED = { base64body: '', evicted: true };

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
});

// The same bytes in every case: pieces of different lengths, every byte value among them.
const chunks = Array.from({ length: 12 }, (_, i) => Buffer.from(Array.from({ length: 700 + i }, (_, j) => (i * 31 + j * 7) & 255)).toString('latin1'));
const whole = Buffer.from(chunks.join(''), 'latin1');

// A response of the page, from its start to its stop; `before` runs once it started, `afterFirstChunk` after its first chunk.
// What the page's listener saw, and what the client heard, come back with the request.
async function respond(page, name, { before = () => {}, afterFirstChunk = () => {} } = {}) {
  const events = [];
  const listener = {
    onStartRequest() { events.push('start'); },
    onDataAvailable(request, stream, offset, count) { events.push(['data', stream.data, offset, count]); },
    onStopRequest(request, status) { events.push(['stop', status]); },
  };
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener,
  });
  const finished = [];
  page.pageNetwork.on(PageNetwork.Events.RequestFinished, (event, payload) => finished.push(payload));
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  engine.offerToInterceptController(channel);
  channel.listener.onStartRequest(channel);
  before();
  let offset = 0;
  chunks.forEach((chunk, i) => {
    channel.listener.onDataAvailable(channel, { data: chunk }, offset, chunk.length);
    offset += chunk.length;
    if (i === 0)
      afterFirstChunk();
  });
  channel.listener.onStopRequest(channel, 0);
  return { events, finished, requestId: String(channel.channelId) };
}

// The page got every byte in the order they came, then the stop, and the request ended.
function assertPageWasServed(name, { events, finished, requestId }) {
  let offset = 0;
  const expected = ['start', ...chunks.map(chunk => { const event = ['data', chunk, offset, chunk.length]; offset += chunk.length; return event; }), ['stop', 0]];
  assert.deepEqual(events, expected, `${name}: the page must get every byte in order, then the stop; it saw ${events.length} events`);
  assert.deepEqual(finished.map(payload => payload.requestId), [requestId], `${name}: the request must end (requestFinished); the client heard ${JSON.stringify(finished.map(payload => payload.requestId))}`);
}

const answerOf = async (page, requestId) => {
  try {
    return plain(await page.pageNetwork.getResponseBody(requestId));
  } catch (e) {
    return { threw: String(e && e.message) };
  }
};

const sizeCounted = page => page.pageNetwork._responseStorage._totalSize;

// The size a body of these bytes counts on a disk that works: what a refused copy must count too.
let workingSize;

test('e: on a disk that works the body is exact and its size is counted', async () => {
  const page = await newPage('e');
  const response = await respond(page, 'e');
  await io.whenIdle();
  assertPageWasServed('e', response);
  const answer = await answerOf(page, response.requestId);
  assert.deepEqual(answer, { base64body: whole.toString('base64') }, `e: the body must be exact; got ${JSON.stringify(answer).slice(0, 80)}`);
  workingSize = sizeCounted(page);
  assert.equal(workingSize, whole.length, `e: the size counted must be the length of the body (${whole.length}); got ${workingSize}`);
});

test('a: a write the disk refuses: the page is served, the request ends, the answer is evicted, the size is counted as ever', async () => {
  io.hooks.write = () => Promise.reject(new Error('NS_ERROR_FILE_NO_DEVICE_SPACE'));
  try {
    const page = await newPage('a');
    const response = await respond(page, 'a');
    await io.whenIdle();
    assertPageWasServed('a', response);
    const answer = await answerOf(page, response.requestId);
    assert.deepEqual(answer, EVICTED, `a: a refused write must answer evicted; got ${JSON.stringify(answer)}`);
    assert.equal(sizeCounted(page), workingSize, `a: the size counted must be the one of a disk that works (${workingSize}); got ${sizeCounted(page)}`);
  } finally {
    delete io.hooks.write;
  }
});

test('b: a folder the disk refuses: the page is served, the request ends, the answer is evicted', async () => {
  io.hooks.makeDirectory = () => Promise.reject(new Error('NS_ERROR_FILE_ACCESS_DENIED'));
  try {
    const page = await newPage('b');
    const response = await respond(page, 'b');
    await io.whenIdle();
    assertPageWasServed('b', response);
    const answer = await answerOf(page, response.requestId);
    assert.deepEqual(answer, EVICTED, `b: a refused folder must answer evicted; got ${JSON.stringify(answer)}`);
    assert.equal(sizeCounted(page), workingSize, `b: the size counted must be the one of a disk that works (${workingSize}); got ${sizeCounted(page)}`);
  } finally {
    delete io.hooks.makeDirectory;
  }
});

test('c: a file removed from outside before it is read: the answer is evicted', async () => {
  const page = await newPage('c');
  const response = await respond(page, 'c');
  await io.whenIdle();
  assertPageWasServed('c', response);
  const entry = page.pageNetwork._responseStorage._responses.get(response.requestId);
  assert.ok(entry && entry.file, 'c: the entry must hold the file of the body at the stop');
  assert.ok(fs.existsSync(entry.file.path), `c: the body must be on disk before it is removed (${entry.file.path})`);
  fs.rmSync(entry.file.path);
  const answer = await answerOf(page, response.requestId);
  assert.deepEqual(answer, EVICTED, `c: a file removed from outside must answer evicted; got ${JSON.stringify(answer)}`);
});

test('d: the profile folder cannot be named while the response arrives: the page is served, the answer is evicted, not an empty body', async () => {
  const getter = Object.getOwnPropertyDescriptor(io.PathUtils, 'localProfileDir');
  const page = await newPage('d');
  try {
    const response = await respond(page, 'd', {
      before: () => Object.defineProperty(io.PathUtils, 'localProfileDir', { configurable: true, get() { throw new Error('NS_ERROR_FAILURE: no profile folder'); } }),
    });
    Object.defineProperty(io.PathUtils, 'localProfileDir', getter);
    await io.whenIdle();
    assertPageWasServed('d', response);
    const answer = await answerOf(page, response.requestId);
    assert.deepEqual(answer, EVICTED, `d: a copy that could not be started must answer evicted; got ${JSON.stringify(answer)}`);
    assert.equal(sizeCounted(page), workingSize, `d: the size counted must be the one of a disk that works (${workingSize}); got ${sizeCounted(page)}`);
  } finally {
    Object.defineProperty(io.PathUtils, 'localProfileDir', getter);
  }
});

test('an id nobody knows is still an error', async () => {
  const page = await newPage('unknown');
  const answer = await answerOf(page, 'no-such-request');
  assert.match(String(answer.threw), /Request "no-such-request" is not found/, `an unknown id must still be "not found"; got ${JSON.stringify(answer)}`);
});
