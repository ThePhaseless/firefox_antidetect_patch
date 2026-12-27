// The copy of a body for the client is written to disk after the bytes went to the page, and nothing the page receives
// waits for it.
//
// A site can measure when its bytes arrive (the timing of a fetch, of a stream's chunks, of an image), so the writing of a
// body must never delay their delivery. By construction, not by timing: NetworkRequest.onDataAvailable hands the bytes to
// the listener of the channel (the page's) before it queues the chunk for the file, and queues it as a step of a chain it
// never awaits. The test takes the disk away: IOUtils.write never resolves (a disk that is stuck), and in a second
// run makeDirectory does not. The listener of the page must still receive every byte, in order, each one inside the call that brought
// it, and onStopRequest after the last of them; the request must end (the client hears requestFinished).
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import { buildWorld } from './_engine.mjs';


const world = buildWorld();
const { engine, registry, Services, PageNetwork, io } = world;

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

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
});

// A disk that never answers a write or a folder.
const never = () => new Promise(() => {});

// The folder of the page never answers, or the folder is made and the write never does.
for (const stuck of ['makeDirectory', 'write']) test(`a disk whose ${stuck} never answers: every byte reaches the page inside the call that brought it, then the stop, and the request ends`, async () => {
  io.hooks[stuck] = never;
  try {
    const page = await newPage('stuck');
    const events = [];
    const listener = {
      onStartRequest() { events.push('start'); },
      onDataAvailable(request, stream, offset, count) { events.push(['data', stream.data, offset, count]); },
      onStopRequest(request, status) { events.push(['stop', status]); },
    };
    const channel = engine.newChannel({
      url: 'https://site.test/stuck',
      browsingContext: page.browsingContext,
      userContextId: page.context.userContextId,
      listener,
    });
    const finished = [];
    page.pageNetwork.on(PageNetwork.Events.RequestFinished, (event, payload) => finished.push(payload));
    Services.obs.notifyObservers(channel, 'http-on-modify-request');
    engine.offerToInterceptController(channel);
    channel.listener.onStartRequest(channel);

    const chunks = Array.from({ length: 40 }, (_, i) => Buffer.alloc(1000 + i, i).toString('latin1'));
    let offset = 0;
    chunks.forEach((chunk, i) => {
      channel.listener.onDataAvailable(channel, { data: chunk }, offset, chunk.length);
      // Inside the call that brought them, the bytes are at the listener of the page, exactly as they came.
      assert.deepEqual(events[events.length - 1], ['data', chunk, offset, chunk.length], `chunk ${i} reached the page at once`);
      offset += chunk.length;
    });
    channel.listener.onStopRequest(channel, 0);

    assert.deepEqual(events.slice(1), [...chunks.map((chunk, i) => ['data', chunk, chunks.slice(0, i).reduce((sum, c) => sum + c.length, 0), chunk.length]), ['stop', 0]],
      'every byte, in order, then the stop');
    assert.equal(events[0], 'start');
    assert.deepEqual(finished.map(payload => payload.requestId), [String(channel.channelId)], 'the request ended: the client hears requestFinished');
    assert.ok(page.pageNetwork._responseStorage._responses.has(String(channel.channelId)), 'the entry is stored at the stop, as ever');
    assert.ok(!io.calls.some(call => call.name === 'write' && stuck === 'makeDirectory'), 'no write was tried before the folder answered');
  } finally {
    delete io.hooks[stuck];
  }
});
