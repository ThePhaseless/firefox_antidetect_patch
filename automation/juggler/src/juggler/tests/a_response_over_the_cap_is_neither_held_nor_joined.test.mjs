// What the parent process holds of a response body that is over the cap of one response (10 MiB), through the real
// NetworkRequest (onStartRequest, onDataAvailable, onStopRequest) and the real ResponseStorage, on the fakes of _engine.mjs.
//
// Such a response is stored as an "evicted" marker and its bytes are thrown away. NetworkRequest used to keep every chunk until
// the end of the response and then join them all (`join('')`) only for ResponseStorage to measure the length and drop the
// string: a 30 MiB response held 30 MiB of chunks while it arrived and allocated 30 MiB more at its end. Now a request stops
// holding its chunks as soon as their sum passes the cap, and does not join a body that is over it. Under the cap nothing changes:
// the chunks are joined at the end and the body is stored as one string.
//
// The tests measure the transient with the GC of V8 exposed from inside this file (no flag on the command line).
//   (b)  30 MiB in chunks of 32 KiB: after all the chunks and a full GC, the heap holds less than 11 MiB more than before the
//        request. Old code: all 30 MiB of chunks are alive until the end of the response. Red there.
//   (b2) the same response: between "all the chunks are in, after a full GC" and the end of the request the heap grows by less
//        than 1 MiB. Old code: onStopRequest joins the chunks into one flat string of 30 MiB while they are alive, nothing
//        allocated after that provokes a GC that could take it away again (the string is garbage at once, but a full GC runs
//        only when V8 decides so, and the few small allocations that follow do not), so the difference is >= 30 MiB. Red there.
//   The rest: the API does not change, the same bytes come back, the same responses are evicted by the caps.
// The thresholds are wide against the differences (30 against 11, 30 against 1). The chunks are made with Buffer.alloc(...)
// .toString('latin1'): a flat string of its own on the heap for every chunk (a slice or a concatenation of a shared string would
// be a rope or the same string again and would cost nothing).
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import v8 from 'node:v8';
import vm from 'node:vm';
import { buildWorld } from './_engine.mjs';

v8.setFlagsFromString('--expose-gc');
const gc = vm.runInNewContext('gc');

const KiB = 1024;
const MiB = 1024 * KiB;
const CHUNK = 32 * KiB;

const world = buildWorld();
const { engine, registry, Services, PageNetwork } = world;

const settle = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

// What a module evaluated in another context answers has that context's prototypes: compared as plain data.
const plain = value => JSON.parse(JSON.stringify(value));

const targets = [];

// A page of its own (the registry's own path, as every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs builds it).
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

// One request of the page, started: push(data) is one onDataAvailable, stop() is onStopRequest(NS_OK).
function open(page, name) {
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener: { onStartRequest() {}, onDataAvailable() {}, onStopRequest() {} },
  });
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  engine.offerToInterceptController(channel);
  channel.listener.onStartRequest(channel);
  return {
    requestId: String(channel.channelId),
    push: data => channel.listener.onDataAvailable(channel, { data }, 0, data.length),
    stop: () => channel.listener.onStopRequest(channel, 0),
  };
}

// A response in one go, for the tests of the answer.
function respond(page, name, chunks) {
  const request = open(page, name);
  for (const chunk of chunks)
    request.push(chunk);
  request.stop();
  return request.requestId;
}

const chunkOf = (i, size) => Buffer.alloc(size, i & 255).toString('latin1');
// Network.getResponseBody answers with a promise (the bytes are read from the file of the body); it is awaited at every use below.
const body = (page, requestId) => page.pageNetwork.getResponseBody(requestId);

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
  await settle();
});

test('a response over the cap is not held while it arrives (30 MiB in chunks of 32 KiB)', async () => {
  const page = await newPage('b');
  gc();
  const base = process.memoryUsage().heapUsed;
  const request = open(page, 'thirty');
  for (let i = 0; i < 960; i++)
    request.push(chunkOf(i, CHUNK));
  gc();
  const held = process.memoryUsage().heapUsed - base;
  assert.ok(held < 11 * MiB, `${(held / MiB).toFixed(2)} MiB held after all the chunks of a response over the cap (the cap is 10 MiB)`);
  request.stop();
});

test('a response over the cap is not joined at its end, and ends as evicted', async () => {
  const page = await newPage('b2');
  const request = open(page, 'thirty-again');
  for (let i = 0; i < 960; i++)
    request.push(chunkOf(i, CHUNK));
  gc();
  const before = process.memoryUsage().heapUsed;
  request.stop();
  const growth = process.memoryUsage().heapUsed - before;
  assert.ok(growth < 1 * MiB, `the end of the request grew the heap by ${(growth / MiB).toFixed(2)} MiB (a joined copy of the body is 30 MiB)`);

  assert.deepEqual(plain(await body(page, request.requestId)), { base64body: '', evicted: true });
  const entry = page.pageNetwork._responseStorage._responses.get(request.requestId);
  assert.equal(entry.evicted, true);
  assert.ok(entry.sequence > 0, 'the marker has its sequence, as the evicted markers always had');
  assert.equal(page.pageNetwork._responseStorage._totalSize, 0);
});

test('the cap of one response: exactly 10 MiB is kept, one byte more is evicted', async () => {
  const page = await newPage('cap');
  const atCap = [];
  for (let i = 0; i < 320; i++)
    atCap.push(chunkOf(i, CHUNK));
  const keptId = respond(page, 'at-cap', atCap);
  const kept = await body(page, keptId);
  assert.equal(kept.evicted, undefined);
  assert.equal(kept.base64body.length, Math.ceil(10 * MiB / 3) * 4);
  assert.equal(page.pageNetwork._responseStorage._totalSize, 10 * MiB);

  const over = [...atCap.map((_, i) => chunkOf(i, CHUNK)), 'x'];
  const evictedId = respond(page, 'over-cap', over);
  assert.deepEqual(plain(await body(page, evictedId)), { base64body: '', evicted: true });
  assert.equal(page.pageNetwork._responseStorage._totalSize, 10 * MiB, 'an evicted response adds nothing to the total of the tab');
});

test('the bytes come back exactly: an empty body, one chunk, many chunks with all 256 byte values', async () => {
  const page = await newPage('bytes');
  assert.deepEqual(plain(await body(page, respond(page, 'empty', []))), { base64body: '' });

  const all = Buffer.from(Array.from({ length: 256 }, (_, i) => i));
  assert.equal((await body(page, respond(page, 'one', [all.toString('latin1')]))).base64body, all.toString('base64'));

  // The 256 values in chunks of 1, 2, 3, ... bytes, then a repeat of them, so that the joins cross every boundary.
  const doubled = Buffer.concat([all, all]);
  const pieces = [];
  for (let at = 0, size = 1; at < doubled.length; at += size, size++)
    pieces.push(doubled.subarray(at, at + size).toString('latin1'));
  assert.ok(pieces.length > 20);
  assert.equal((await body(page, respond(page, 'many', pieces))).base64body, doubled.toString('base64'));

  await assert.rejects(async () => body(page, 'no-such-request'), /is not found/);
});

test('the cap of the tab evicts the same responses as before', async () => {
  const page = await newPage('total');
  const Storage = page.pageNetwork._responseStorage.constructor;
  // 10 bytes for the tab, 100 for one response, 100 entries.
  page.pageNetwork._responseStorage = new Storage(10, 100, 100);
  const storage = page.pageNetwork._responseStorage;
  const evicted = async id => (await body(page, id)).evicted === true;

  const r1 = respond(page, 'r1', ['aa', 'aaaa']);                  // 6
  assert.equal(storage._totalSize, 6);
  const r2 = respond(page, 'r2', ['bbb', 'bbb']);                  // 12 > 10: the oldest goes (6 left)
  assert.equal(await evicted(r1), true);
  assert.equal(await evicted(r2), false);
  assert.equal(storage._totalSize, 6);
  assert.equal((await body(page, r2)).base64body, Buffer.from('bbbbbb').toString('base64'));

  const r3 = respond(page, 'r3', ['cc', 'cc']);                    // 10: not over
  assert.equal(storage._totalSize, 10);
  assert.equal(await evicted(r2), false);
  assert.equal(await evicted(r3), false);

  const r4 = respond(page, 'r4', ['d']);                           // 11 > 10: r1 (nothing left of it), then r2
  assert.equal(await evicted(r2), true);
  assert.equal(await evicted(r3), false);
  assert.equal(await evicted(r4), false);
  assert.equal(storage._totalSize, 5);

  const r5 = respond(page, 'r5', ['e'.repeat(60), 'e'.repeat(41)]); // 101 > 100: a marker, adds nothing
  assert.equal(await evicted(r5), true);
  assert.equal(storage._totalSize, 5);
  assert.equal((await body(page, r3)).base64body, Buffer.from('cccc').toString('base64'));
});
