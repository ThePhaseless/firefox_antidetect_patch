// What the parent process holds, in JS memory, of the bodies of the responses of one page: through the real NetworkRequest
// (onStartRequest, onDataAvailable, onStopRequest) and the real ResponseStorage, on the fakes of _engine.mjs (IOUtils over real files).
//
// A page held up to 100 MiB of bodies (the cap of one page) as strings of the JS heap, in the parent process, for as long as
// the page lived. The bodies are now files in the profile (juggler-bodies/<page>/), and the page holds one small entry per
// response: the path, the length, the encodings and the promise of the last write. The caps, the evictions and the answer of
// Network.getResponseBody are the same (a_response_body_read_from_disk_is_the_body_that_was_held.test.mjs).
//
// The measure: 12 responses of 7.5 MiB each (each under the 10 MiB of one response) = 90 MiB in one page (under its 100 MiB),
// every one in chunks of 32 KiB, as the network delivers them. After the last stop, the queued writes done and a full GC,
// what the JS of the process holds more than before them (and after a warm-up response of the same 7.5 MiB) is the heap plus
// the external memory (the ArrayBuffers of the chunks are there, not in the heap).
//   Old code: every body is a string of the heap: +90 MiB. Red there, by assertion.
//   Now: only the entries. The threshold is a formula:
//     held < ENTRIES * ENTRY_BYTES + SLACK
//   ENTRIES is the number of responses (12). ENTRY_BYTES is the size of one entry with its BodyFile, its path and its
//   chain of promises: 1050 bytes measured on 1,000 responses of one byte (heap + external, after a full GC), 2 KiB stated
//   (the paths of this test are longer); a chunk kept per entry (32 KiB) or a body kept (7.5 MiB) is far over it.
//   SLACK is what the heap does between two measures that is not an entry. The warm-up takes the road of the measure on
//   another page (one body of 7.5 MiB, then one response of two chunks), so V8 has compiled it before the first read; bytecode is
//   not flushed (--no-flush-bytecode), since a flush inside the measure frees about 0.8 MiB and would hide what is held.
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import v8 from 'node:v8';
import vm from 'node:vm';
import { buildWorld } from './_engine.mjs';

v8.setFlagsFromString('--expose-gc');
// The backing store of a dead ArrayBuffer is released by a sweeper that runs after the GC on another thread, and nothing
// says when it is done: a read could count 9.7 MiB of dead chunks. With the sweep inside the GC, the GC that returns is done.
v8.setFlagsFromString('--no-concurrent-array-buffer-sweeping');
v8.setFlagsFromString('--no-flush-bytecode');
const gc = vm.runInNewContext('gc');

const KiB = 1024;
const MiB = 1024 * KiB;
const CHUNK = 32 * KiB;

const world = buildWorld();
const { engine, registry, Services, PageNetwork, io, bodyTee } = world;

// The fakes write down what they are asked, for the tests that look: every chunk the copy service's tee was given
// (bodyTee.opened[].copy.received) and every call to the disk (io.calls, one write a chunk). The real ones keep neither.
// Both lists are emptied, so that what is measured is what the product holds.
const forgetWhatTheFakesWroteDown = () => {
  for (const { copy } of bodyTee.opened)
    copy.received.length = 0;
  io.calls.length = 0;
};

const settle = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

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

// One response of the page in chunks: start, `chunks` pushes of `chunk` (the same string every time, it costs nothing), stop.
function respond(page, name, chunk, chunks) {
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener: { onStartRequest() {}, onDataAvailable() {}, onStopRequest() {} },
  });
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  engine.offerToInterceptController(channel);
  channel.listener.onStartRequest(channel);
  for (let i = 0; i < chunks; i++)
    channel.listener.onDataAvailable(channel, { data: chunk }, 0, chunk.length);
  channel.listener.onStopRequest(channel, 0);
  return String(channel.channelId);
}

// The JS memory of the process: the heap and the external memory (ArrayBuffers) after a full GC.
// GC and a turn of the event loop are repeated until two reads in a row do not go down (at most 50 turns), never a fixed time.
const held = async () => {
  const read = () => {
    const usage = process.memoryUsage();
    return usage.heapUsed + usage.external;
  };
  let last = Infinity;
  for (let turn = 0; turn < 50; turn++) {
    gc();
    await new Promise(resolve => setImmediate(resolve));
    const now = read();
    if (now >= last)
      return now;
    last = now;
  }
  return last;
};

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
  await settle();
});

const BODIES = 12;
const CHUNKS_PER_BODY = 240;              // 240 * 32 KiB = 7.5 MiB
const ENTRY_BYTES = 2 * KiB;
const SLACK = 256 * KiB;

test('90 MiB of bodies in one page: the JS memory holds the entries, not the bytes', async () => {
  // One body of the same size on another page before the measure: the code it runs is compiled. The last response is a small
  // one, so that code keeping only the last body would hold 64 KiB at the first read and 7.5 MiB at the second.
  const warmUp = await newPage('warm-up');
  respond(warmUp, 'warm-up', Buffer.alloc(CHUNK, 1).toString('latin1'), CHUNKS_PER_BODY);
  await io.whenIdle();
  respond(warmUp, 'last-of-the-warm-up', Buffer.alloc(CHUNK, 1).toString('latin1'), 2);
  await io.whenIdle();
  forgetWhatTheFakesWroteDown();
  const page = await newPage('bodies');
  const before = await held();

  const ids = [];
  for (let i = 0; i < BODIES; i++) {
    ids.push(respond(page, `body-${i}`, Buffer.alloc(CHUNK, i + 10).toString('latin1'), CHUNKS_PER_BODY));
    // The network does not deliver 90 MiB in one turn: the writes of a body are done before the next one comes.
    await io.whenIdle();
    forgetWhatTheFakesWroteDown();
  }
  const growth = await held() - before;

  const storage = page.pageNetwork._responseStorage;
  assert.equal(storage._totalSize, BODIES * CHUNKS_PER_BODY * CHUNK, 'every body is stored: none is over a cap');
  const limit = BODIES * ENTRY_BYTES + SLACK;
  assert.ok(growth < limit,
    `${(growth / MiB).toFixed(2)} MiB held by JS after ${BODIES * CHUNKS_PER_BODY * CHUNK / MiB} MiB of bodies (the formula allows ${BODIES} entries x ${ENTRY_BYTES / KiB} KiB + ${SLACK / KiB} KiB = ${(limit / MiB).toFixed(2)} MiB)`);

  // The bytes are all there, for whoever asks: the last body comes back as it was sent.
  const last = await page.pageNetwork.getResponseBody(ids[BODIES - 1]);
  assert.ok(Buffer.alloc(CHUNKS_PER_BODY * CHUNK, BODIES - 1 + 10).equals(Buffer.from(last.base64body, 'base64')));
});
