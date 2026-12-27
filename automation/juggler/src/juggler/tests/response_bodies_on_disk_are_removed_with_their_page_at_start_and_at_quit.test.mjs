// Where the bodies of the responses live on disk, and when they go, through the real NetworkRequest, ResponseStorage,
// PageNetwork and NetworkObserver on the fakes of _engine.mjs (IOUtils and PathUtils over real files in a folder of their own).
//
// The files are in <local profile folder>/juggler-bodies/<page id>/, never in cache2 or storage/ (the HTTP cache and the quota
// manager of a site must not see them: navigator.storage.estimate() and the cache stay what they were).
//   - an entry that is evicted loses its file (a navigation, the cap of a page, the cap of the entries);
//   - a request that ends without storing its body (it failed, or its response is over the cap) leaves no file;
//   - the folder of a page is removed when the page is closed, with the files of the requests that did not end;
//   - the whole root is removed when Juggler starts (the leftovers of a run that crashed; the profile is locked by one
//     process, so nothing under it belongs to anyone else) and at quit-application;
//   - a body written while the cleanup of the start is still under way is not lost to it: every write waits for it.
//
// Run: node --test juggler/tests/*.test.mjs

import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { buildWorld } from './_engine.mjs';

const MiB = 1024 * 1024;

// The leftover of a crashed run: a folder of a page that does not exist any more, with a body in it. The first remove (the
// cleanup of the start) is held at a gate that the test opens itself, after the first body arrived: no clock decides whether
// the body is written while the cleanup is under way.
const leftoverName = path.join('juggler-bodies', 'page-of-a-crashed-run', '1234');
let cleanupDone = false;
let leftover;
let openCleanup;
const cleanupGate = new Promise(resolve => { openCleanup = resolve; });
const world = buildWorld({
  beforeJugglerStarts(io) {
    leftover = path.join(io.profile, leftoverName);
    fs.mkdirSync(path.dirname(leftover), { recursive: true });
    fs.writeFileSync(leftover, 'the body of a request of a run that crashed');
    io.hooks.remove = async (real, ...args) => {
      await cleanupGate;
      const result = await real(...args);
      cleanupDone = true;
      delete io.hooks.remove;
      return result;
    };
  },
});
const { engine, registry, Services, PageNetwork, io } = world;
const root = path.join(io.profile, 'juggler-bodies');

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
  return { context, window, tab, browsingContext, target, pageNetwork: PageNetwork.forPageTarget(target) };
}

function open(page, name, { navigation } = {}) {
  const channel = engine.newChannel({
    url: `https://site.test/${name}`,
    browsingContext: page.browsingContext,
    userContextId: page.context.userContextId,
    listener: { onStartRequest() {}, onDataAvailable() {}, onStopRequest() {} },
  });
  if (navigation !== undefined) {
    channel.isMainDocumentChannel = true;
    channel.properties.set('juggler.loadIdentifier', String(navigation));
  }
  Services.obs.notifyObservers(channel, 'http-on-modify-request');
  engine.offerToInterceptController(channel);
  channel.listener.onStartRequest(channel);
  return { channel, requestId: String(channel.channelId) };
}

function push(request, bytes, size = 8192) {
  for (let at = 0; at < bytes.length; at += size) {
    const piece = bytes.subarray(at, at + size).toString('latin1');
    request.channel.listener.onDataAvailable(request.channel, { data: piece }, 0, piece.length);
  }
}

function respond(page, name, bytes, options) {
  const request = open(page, name, options);
  push(request, bytes);
  request.channel.listener.onStopRequest(request.channel, 0);
  return request.requestId;
}

const pageFolder = page => path.join(root, page.target.id());
const filesOf = folder => (fs.existsSync(folder) ? fs.readdirSync(folder).sort() : []);
const walk = folder => fs.readdirSync(folder, { withFileTypes: true })
    .flatMap(entry => (entry.isDirectory() ? walk(path.join(folder, entry.name)) : [path.join(folder, entry.name)]));

after(async () => {
  for (const target of targets) {
    try { target.close(); } catch (e) { /* closed already */ }
  }
  openCleanup();                          // a test that failed before it opened the gate must not leave the cleanup waiting
  await io.whenIdle();
});

test('the start of Juggler removes the leftovers of a run that crashed, and a body written meanwhile is kept', async () => {
  assert.ok(fs.existsSync(leftover), 'the leftover was planted before the start');
  const page = await newPage('start');
  assert.equal(cleanupDone, false, 'the cleanup of the start is still under way when the first body arrives');
  const body = Buffer.from('a body written while the cleanup is under way');
  const requestId = respond(page, 'first', body);
  await settle();
  assert.equal(cleanupDone, false, 'the cleanup of the start is still under way after the first body arrived');
  assert.deepEqual(io.calls.filter(call => call.name === 'write'), [], 'no body is written while the cleanup of the start is under way');
  openCleanup();
  await io.whenIdle();
  assert.equal(cleanupDone, true);
  assert.equal(fs.existsSync(leftover), false, 'the leftover is gone');
  assert.equal(fs.existsSync(path.dirname(leftover)), false, 'and its folder with it');
  assert.equal((await page.pageNetwork.getResponseBody(requestId)).base64body, body.toString('base64'), 'the first body of the run was not lost');
});

test('the bodies are files of the page folder in the profile, and nowhere else', async () => {
  const page = await newPage('files');
  const body = Buffer.alloc(100 * 1024, 5);
  const stored = respond(page, 'stored', body);
  const inFlight = open(page, 'in-flight');
  push(inFlight, Buffer.alloc(40000, 6));
  respond(page, 'over-the-cap', Buffer.alloc(10 * MiB + 1, 7));
  const failed = open(page, 'failed');
  push(failed, Buffer.alloc(40000, 8));
  failed.channel.listener.onStopRequest(failed.channel, 0x804b0002);
  await io.whenIdle();

  // Only the stored response and the one in flight have a file; the one over the cap and the one that failed have none.
  const folder = pageFolder(page);
  assert.equal(filesOf(folder).length, 2, `the files of the page: ${filesOf(folder)}`);
  const contents = filesOf(folder).map(name => fs.readFileSync(path.join(folder, name)));
  assert.ok(contents.some(bytes => bytes.equals(body)), 'the body of the stored response is in a file of the page folder, as it was sent');

  // Every file of the profile is under the root of the bodies: nothing in cache2, storage/ or anywhere else.
  for (const file of walk(io.profile))
    assert.ok(file.startsWith(root + path.sep), `${file} is not under ${root}`);
});

test('an entry that is evicted loses its file', async () => {
  const page = await newPage('evicted');
  const documentA = respond(page, 'a', Buffer.from('<html>A</html>'), { navigation: 1 });
  const subresourceA = respond(page, 'a.js', Buffer.from('a script of A'));
  const documentB = respond(page, 'b', Buffer.from('<html>B</html>'), { navigation: 2 });
  await io.whenIdle();
  assert.equal(filesOf(pageFolder(page)).length, 3);
  page.pageNetwork.onMainFrameNavigationCommitted('nav-2');
  await io.whenIdle();
  assert.deepEqual(filesOf(pageFolder(page)), [documentB], 'the files of what the tab left are gone, the one of the document that committed stays');
  assert.equal((await page.pageNetwork.getResponseBody(documentA)).evicted, true);
  assert.equal((await page.pageNetwork.getResponseBody(subresourceA)).evicted, true);
});

test('the cap of the page and the cap of the entries remove the files of the entries they drop', async () => {
  const page = await newPage('caps');
  const size = 9.5 * MiB;
  const ids = [];
  for (let i = 0; i < 11; i++)
    ids.push(respond(page, `big-${i}`, Buffer.alloc(size, 30 + i)));
  await io.whenIdle();
  assert.equal(filesOf(pageFolder(page)).length, 10, 'the 11th body of 9.5 MiB evicted the first: ten files stay');
  assert.equal(filesOf(pageFolder(page)).includes(ids[0]), false);

  const entries = await newPage('entries');
  const first = respond(entries, 'n-0', Buffer.from([0]));
  for (let i = 1; i < 2003; i++)
    respond(entries, `n-${i}`, Buffer.from([i & 255]));
  await io.whenIdle();
  assert.equal(filesOf(pageFolder(entries)).length, 2000, 'a file for every entry that is kept');
  assert.equal(filesOf(pageFolder(entries)).includes(first), false);
});

test('closing the page removes its folder, with the file of a request that never ended', async () => {
  const page = await newPage('closing');
  respond(page, 'done', Buffer.alloc(1000, 1));
  const inFlight = open(page, 'never-ends');
  push(inFlight, Buffer.alloc(5000, 2));
  await io.whenIdle();
  assert.equal(filesOf(pageFolder(page)).length, 2);
  const other = await newPage('stays');
  respond(other, 'kept', Buffer.alloc(1000, 3));
  await io.whenIdle();

  page.window.gBrowser.removeTab(page.tab);
  await io.whenIdle();
  assert.equal(fs.existsSync(pageFolder(page)), false, 'the folder of the closed page is gone');
  assert.equal(filesOf(pageFolder(other)).length, 1, 'the folder of the other page is not touched');
});

test('quit-application removes the whole root', async () => {
  const page = await newPage('quit');
  respond(page, 'before-the-quit', Buffer.alloc(1000, 4));
  await io.whenIdle();
  assert.ok(fs.existsSync(root));
  Services.obs.notifyObservers(null, 'quit-application');
  await io.whenIdle();
  assert.equal(fs.existsSync(root), false, 'nothing of the bodies is left in the profile');
});
