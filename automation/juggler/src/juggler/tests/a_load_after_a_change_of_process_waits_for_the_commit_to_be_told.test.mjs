// A load of the client that waits for a change of process starts when the page is in its new process, and every load is
// answered after the client was told the end of the navigations that were still to be told when it started.
//
// The change is over in the parent (DidChangeBrowserRemoteness and one task) before the parent has heard of the document
// of the new process: a goto answered there was answered before the commit that had moved the page, which the client then
// took for the end of its own navigation. The load itself cannot wait for that end: a document that has its start and
// not its end does not commit until its server says the rest, and the load is what cuts it.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { makePage, turns, goto } from './_switch_gate_page.mjs';

const TOP = 'mainframe-9';
const request = (page, requestId, navigationId, url) =>
    page.handler._handleNetworkEvent('Network.requestWillBeSent', { requestId, navigationId, url }, TOP);

// The page is moving: navigation nav-1 to b.test was requested, the parent changes process, and the client says goto.
async function moving() {
  const page = makePage();
  request(page, '1', 'nav-1', 'http://b.test/moved');
  page.changeStarts(1);
  const answer = goto(page);
  await turns();
  return { page, answer };
}
const changeOver = async page => {
  page.changeEnds();
  page.runTasks();
  await turns();
};
const loads = page => page.loads.map(load => load[0]);
const committed = page => page.handler._frameNavigations.onDocumentInserted(TOP, 'http://b.test/moved', '', undefined);

// Whether the answer of the goto has been given.
function watch(answer) {
  const state = { given: false };
  answer.then(() => state.given = true);
  return state;
}

test('the goto starts with the change over and is answered after the commit that moved the page was told', async () => {
  const { page, answer } = await moving();
  const said = watch(answer);
  await changeOver(page);
  assert.deepEqual(loads(page), ['loadURI'], 'the page is in its new process');
  assert.equal(said.given, false, 'the client has not heard of the commit');
  committed(page);
  await answer;
  request(page, '2', 'nav-2', 'http://c.test/next');
  const told = page.events.filter(([name]) => name === 'Page.navigationStarted' || name === 'Page.navigationCommitted')
      .map(([name, payload]) => `${name} ${payload.navigationId}`);
  assert.deepEqual(told, ['Page.navigationStarted nav-1', 'Page.navigationCommitted nav-1', 'Page.navigationStarted nav-2']);
});

test('a commit told before the change is over: the goto still waits for the change', async () => {
  const { page, answer } = await moving();
  committed(page);
  await turns();
  assert.deepEqual(loads(page), []);
  await changeOver(page);
  await answer;
  assert.deepEqual(loads(page), ['loadURI']);
});

// The document that moved the page has its start and not its end: it commits only when its server says the rest, which it
// may never do. The goto that cuts it is answered at the end of its own navigation.
for (const [how, end] of [
  ['commits', Object.assign(page => page.handler._frameNavigations.onDocumentInserted(TOP, 'http://c.test/next', '', undefined), { tells: 'Page.navigationCommitted' })],
  ['is aborted', Object.assign(page => page.handler._frameNavigations.onDocumentRequestFailed(TOP, 'nav-2', 'NS_BINDING_ABORTED'), { tells: 'Page.navigationAborted' })],
]) {
  test(`the moved navigation never ends and the goto's own ${how}: the goto is answered`, async () => {
    const { page, answer } = await moving();
    const said = watch(answer);
    await changeOver(page);
    request(page, '2', 'nav-2', 'http://c.test/next');
    await turns();
    assert.equal(said.given, false);
    end(page);
    const toldBeforeTheAnswer = await answer.then(() => page.events.filter(([name]) => name === end.tells)
        .map(([, payload]) => payload.navigationId));
    assert.ok(toldBeforeTheAnswer.includes('nav-2'), 'the client has the end of its own navigation before the answer');
  });
}

// The back-forward cache restores the page of the entry: the navigation that moved the page is dropped by the registry
// and never told an end. The commit of the restored document releases the answer of goBack.
test('a goBack restored from the cache while the moved navigation never ends is answered at the restored commit', async () => {
  const { page } = await moving();
  await changeOver(page);
  committed(page);
  await turns();
  request(page, '3', 'nav-3', 'http://e.test/stuck');
  page.changeStarts(3);
  const answer = page.handler['Page.goBack']({});
  const said = watch(answer);
  await changeOver(page);
  assert.equal(said.given, false);
  page.handler._frameNavigations.onDocumentRestored(TOP, 'http://a.test/start', '');
  await answer;
  const commits = page.events.filter(([name]) => name === 'Page.navigationCommitted').map(([, p]) => p.navigationId);
  assert.ok(commits.at(-1).startsWith('nav-bfcache-'));
});

// Every other way the navigation ends.
for (const errorText of ['NS_ERROR_INVALID_CONTENT_ENCODING', 'NS_ERROR_NET_RESET', 'NS_BINDING_ABORTED']) {
  test(`the moved navigation ends in ${errorText}: the goto is answered`, async () => {
    const { page, answer } = await moving();
    const said = watch(answer);
    await changeOver(page);
    assert.equal(said.given, false);
    // NS_BINDING_ABORTED of a request the parent carries is ended by the end of that request, the others by the process.
    if (errorText === 'NS_BINDING_ABORTED')
      page.handler._frameNavigations.onDocumentRequestFailed(TOP, 'nav-1', errorText);
    else
      page.handler._frameNavigations.onNavigationAborted(TOP, 'nav-1', errorText);
    await answer;
    assert.deepEqual(loads(page), ['loadURI']);
  });
}

// The change is over in the parent and the commit of the navigation that moved the page is not told yet: a goto said in
// that window finds no change in flight, loads at once, and is still answered after the commit.
test('a goto between the end of the change and the commit is answered after the commit', async () => {
  const page = makePage();
  request(page, '1', 'nav-1', 'http://b.test/moved');
  page.changeStarts(1);
  await changeOver(page);
  const answer = goto(page);
  const said = watch(answer);
  await turns();
  assert.deepEqual(loads(page), ['loadURI']);
  assert.equal(said.given, false, 'the client has not heard of the commit');
  committed(page);
  await answer;
});

// The new document starts a navigation of its own before the parent has heard of the document: two ends are still to be
// told when the goto loads, and the client would take either commit, told after the answer, for the goto's own.
for (const [how, end] of [
  ['commits', committed],
  ['is aborted', page => page.handler._frameNavigations.onDocumentRequestFailed(TOP, 'nav-1', 'NS_BINDING_ABORTED')],
]) {
  test(`with two ends to be told the older one ${how} and releases nothing alone`, async () => {
    const { page, answer } = await moving();
    request(page, '9', 'nav-9', 'http://d.test/slow');
    const said = watch(answer);
    await changeOver(page);
    end(page);
    await turns();
    assert.equal(said.given, false, 'the end of nav-9 is still to be told');
    page.handler._frameNavigations.onDocumentRequestFailed(TOP, 'nav-9', 'NS_BINDING_ABORTED');
    await answer;
    assert.deepEqual(loads(page), ['loadURI']);
  });
}

test('with no end to be told the goto is answered in the turn of its command', async () => {
  const page = makePage();
  const said = watch(goto(page));
  await turns();
  assert.equal(said.given, true);
  assert.equal(page.handler._repliesHeld.size, 0);
});

test('a frame that ends releases the replies held for it', async () => {
  const { page, answer } = await moving();
  const said = watch(answer);
  await changeOver(page);
  assert.equal(said.given, false);
  page.handler._onFrameDetached(TOP);
  await answer;
});

test('the process of the new document crashes, or the page is closed: the goto is released', async () => {
  const { page, answer } = await moving();
  const said = watch(answer);
  await changeOver(page);
  assert.equal(said.given, false);
  await page.handler.dispose().catch(() => {});
  await answer;
  assert.deepEqual(loads(page), ['loadURI']);
});

test('a change with no navigation in flight is over when the page is in its new process', async () => {
  const page = makePage();
  page.changeStarts(1);
  const answer = goto(page);
  await turns();
  await changeOver(page);
  await answer;
  assert.deepEqual(loads(page), ['loadURI']);
});
