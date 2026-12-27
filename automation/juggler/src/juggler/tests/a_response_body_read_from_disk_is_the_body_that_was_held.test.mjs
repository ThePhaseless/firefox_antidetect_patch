// What Network.getResponseBody answers, for every kind of response and for every way a body is evicted, through the real
// NetworkRequest and the real ResponseStorage on the fakes of _engine.mjs.
//
// The bodies of the responses used to be strings in the JS heap; they are files in the profile and the answer is read from
// them (response_bodies_are_held_on_disk_not_in_the_js_heap.test.mjs). The answer must be the same, byte for byte, evicted
// markers included. Every expected value here is computed by the test from the bytes it sent (the original body, the rule
// of a cap), never copied from a run: so the same test is green on the code that held the strings and on the code that reads
// the files, and that is the proof that the answer did not change.
//
//   identity, gzip, br          the body of an encoded response is the decoded one (the encoding the response says)
//   fulfill                     a fulfilled request comes with its decoded body, whatever encoding the channel says
//   intercepted, service worker the body is the same whether interception held the request or a service worker answered it
//   evicted                     over the cap of one response; over the cap of the page (the oldest go); the navigation (what the
//                               tab left); the cap of the entries (the oldest entry is not found at all)
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import zlib from 'node:zlib';
import { buildWorld } from './_engine.mjs';

const KiB = 1024;
const MiB = 1024 * KiB;

const world = buildWorld();
const { engine, registry, Services, PageNetwork, observer } = world;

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

// A request of the page, announced and started. `navigation`: the id of the load this is the main document of.
function open(page, name, { contentEncoding, navigation } = {}) {
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener: { onStartRequest() {}, onDataAvailable() {}, onStopRequest() {} },
    contentEncoding,
  });
  if (navigation !== undefined) {
    channel.isMainDocumentChannel = true;
    channel.properties.set('juggler.loadIdentifier', String(navigation));
  }
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  const intercepted = engine.offerToInterceptController(channel);
  if (intercepted) {
    Object.assign(intercepted, {
      synthesizeStatus() {}, synthesizeHeader() {}, startSynthesizedResponse() {}, finishSynthesizedResponse() {},
    });
  }
  channel.listener.onStartRequest(channel);
  return { channel, intercepted, requestId: String(channel.channelId) };
}

// The bytes as the network gives them: pieces of `size` bytes, as binary strings.
function push(request, bytes, size = 8191) {
  const { channel } = request;
  for (let at = 0; at < bytes.length; at += size) {
    const piece = bytes.subarray(at, at + size).toString('latin1');
    channel.listener.onDataAvailable(channel, { data: piece }, 0, piece.length);
  }
}
const stop = request => request.channel.listener.onStopRequest(request.channel, 0);

function respond(page, name, bytes, options) {
  const request = open(page, name, options);
  push(request, bytes);
  stop(request);
  return request.requestId;
}

const answer = async (page, requestId) => plain(await page.pageNetwork.getResponseBody(requestId));
const EVICTED = { base64body: '', evicted: true };

// Every byte value, in an order that repeats rarely: the decoders and the copies are tested on all of them.
const original = Buffer.from(Array.from({ length: 70000 }, (_, i) => (i * 7 + (i >> 8)) & 255));
const originalBase64 = original.toString('base64');

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
  await settle();
});

test('identity: the body comes back as it was sent', async () => {
  const page = await newPage('identity');
  assert.deepEqual(await answer(page, respond(page, 'plain', original)), { base64body: originalBase64 });
  assert.deepEqual(await answer(page, respond(page, 'empty', Buffer.alloc(0))), { base64body: '' });
});

test('gzip and br: the body of an encoded response is the decoded one', async () => {
  const page = await newPage('encoded');
  const gzipped = respond(page, 'gzip', zlib.gzipSync(original), { contentEncoding: 'gzip' });
  const brotli = respond(page, 'br', zlib.brotliCompressSync(original), { contentEncoding: 'br' });
  assert.deepEqual(await answer(page, gzipped), { base64body: originalBase64 });
  assert.deepEqual(await answer(page, brotli), { base64body: originalBase64 });
});

test('a fulfilled request comes with its decoded body, whatever encoding the channel says', async () => {
  const page = await newPage('fulfill');
  page.pageNetwork.enableRequestInterception();
  const request = open(page, 'fulfilled', { contentEncoding: 'gzip' });
  assert.ok(request.intercepted, 'the request is held by interception');
  page.pageNetwork.fulfillInterceptedRequest(request.requestId, 200, 'OK', [], originalBase64);
  // What the engine then delivers is the synthesized body, not gzip.
  push(request, original);
  stop(request);
  assert.deepEqual(await answer(page, request.requestId), { base64body: originalBase64 });
  page.pageNetwork.disableRequestInterception();
});

test('an intercepted request that is resumed has the body of its response', async () => {
  const page = await newPage('intercepted');
  page.pageNetwork.enableRequestInterception();
  const request = open(page, 'resumed', { contentEncoding: 'gzip' });
  assert.ok(request.intercepted, 'the request is held by interception');
  page.pageNetwork.resumeInterceptedRequest(request.requestId);
  push(request, zlib.gzipSync(original));
  stop(request);
  assert.deepEqual(await answer(page, request.requestId), { base64body: originalBase64 });
  page.pageNetwork.disableRequestInterception();
});

test('a response a service worker answered has the body of its response', async () => {
  const page = await newPage('service-worker');
  const request = open(page, 'from-the-worker');
  Services.obs.notifyObservers(request.channel, 'service-worker-synthesized-response');
  assert.equal(observer._channelToRequest.get(request.channel)._fulfilledByServiceWorker, true, 'the worker is noted');
  push(request, original);
  stop(request);
  assert.deepEqual(await answer(page, request.requestId), { base64body: originalBase64 });
});

test('the cap of one response: 10 MiB is the body, one byte more is evicted', async () => {
  const page = await newPage('one-response');
  const atCap = Buffer.alloc(10 * MiB, 3);
  assert.ok(atCap.equals(Buffer.from((await answer(page, respond(page, 'at-cap', atCap))).base64body, 'base64')));
  assert.deepEqual(await answer(page, respond(page, 'over-cap', Buffer.alloc(10 * MiB + 1, 3))), EVICTED);
  assert.equal(page.pageNetwork._responseStorage._totalSize, 10 * MiB, 'an evicted response adds nothing to the total of the tab');
});

test('the cap of the page: the oldest bodies are evicted until the total is under 100 MiB', async () => {
  const page = await newPage('page-cap');
  const size = 9.5 * MiB;
  const ids = [];
  const bodies = [];
  // The rule: a body is added; over the cap (100 MiB), the oldest go, one after the other, until the total is under it.
  const kept = [];
  let total = 0;
  for (let i = 0; i < 11; i++) {
    bodies.push(Buffer.alloc(size, 20 + i));
    ids.push(respond(page, `big-${i}`, bodies[i]));
    kept.push(i);
    total += size;
    while (total > 100 * MiB) {
      kept.shift();
      total -= size;
    }
  }
  const expectedKept = new Set(kept);
  assert.equal(expectedKept.size, 10, 'the model: the 11th body of 9.5 MiB evicts the first only');
  for (let i = 0; i < 11; i++) {
    const got = await answer(page, ids[i]);
    if (expectedKept.has(i))
      assert.ok(bodies[i].equals(Buffer.from(got.base64body, 'base64')), `body ${i} comes back as it was sent`);
    else
      assert.deepEqual(got, EVICTED, `body ${i} is evicted`);
  }
  assert.equal(page.pageNetwork._responseStorage._totalSize, expectedKept.size * size);
});

test('a navigation: the bodies of what the tab left are evicted, the document that committed keeps its own', async () => {
  const page = await newPage('navigation');
  const A = Buffer.from('<html>document A</html>');
  const styleOfA = Buffer.from('a stylesheet of A');
  const B = Buffer.from('<html>document B</html>');
  const scriptOfB = Buffer.from('a script of B');
  const documentA = respond(page, 'a', A, { navigation: 1 });
  const subresourceOfA = respond(page, 'a.css', styleOfA);
  const documentB = respond(page, 'b', B, { navigation: 2 });
  const subresourceOfB = respond(page, 'b.js', scriptOfB);
  page.pageNetwork.onMainFrameNavigationCommitted('nav-2');
  assert.deepEqual(await answer(page, documentA), EVICTED);
  assert.deepEqual(await answer(page, subresourceOfA), EVICTED);
  assert.deepEqual(await answer(page, documentB), { base64body: B.toString('base64') });
  assert.deepEqual(await answer(page, subresourceOfB), { base64body: scriptOfB.toString('base64') });
  assert.equal(page.pageNetwork._responseStorage._totalSize, B.length + scriptOfB.length);
});

test('the cap of the entries: past 2000 the oldest entry is not found at all', async () => {
  const page = await newPage('entries');
  const ids = [];
  for (let i = 0; i < 2003; i++)
    ids.push(respond(page, `n-${i}`, Buffer.from([i & 255])));
  assert.equal(page.pageNetwork._responseStorage._responses.size, 2000);
  for (let i = 0; i < 3; i++)
    await assert.rejects(() => answer(page, ids[i]), /is not found/);
  for (const i of [3, 1000, 2002])
    assert.deepEqual(await answer(page, ids[i]), { base64body: Buffer.from([i & 255]).toString('base64') });
  assert.equal(page.pageNetwork._responseStorage._totalSize, 2000);
});

test('a request that is not found is an error', async () => {
  const page = await newPage('not-found');
  await assert.rejects(async () => page.pageNetwork.getResponseBody('no-such-request'), /Request "no-such-request" is not found/);
});
