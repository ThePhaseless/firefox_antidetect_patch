// A load of the client that starts while Firefox moves the page to another process waits for the move to end.
//
// A load started then goes to the browsing context the move replaces, and the parent ends it with NS_BINDING_ABORTED
// "Process Switch Abort: replaced browsing context" (DocumentLoadListener::MaybeTriggerProcessSwitch): 33 goto of 33
// issued within 10 ms of the response of a cross-site location.replace. The real PageHandler and the real SwitchGate
// run here on a <browser> whose method the engine calls as CanonicalBrowsingContext::ChangeRemoteness does: through
// the XPCOM proxy of the element (getInterfaceProxy, toolkit/content/customElements.js), which reads the property
// from the element itself.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { makePage, turns, goto } from './_switch_gate_page.mjs';

test('with no change in flight the load starts inside the command, as before', () => {
  const page = makePage();
  goto(page);
  assert.deepEqual(page.loads, [['loadURI', page.top.id, 'http://c.test/next']]);
});

test('a goto during a change waits, and loads into the context that replaced the old one', async () => {
  const page = makePage();
  const old = page.top.id;
  page.changeStarts(1);
  const answer = goto(page);
  await turns();
  assert.deepEqual(page.loads, []);
  page.changeEnds();
  await turns();
  assert.deepEqual(page.loads, [], 'the parent resumes the load of the change after the event: one task later');
  page.runTasks();
  await answer;
  assert.notEqual(page.top.id, old);
  assert.deepEqual(page.loads, [['loadURI', page.top.id, 'http://c.test/next']]);
});

test('the method of the element still runs, on the element, and its promise is the one the engine gets', async () => {
  const page = makePage();
  assert.equal(await page.changeStarts(1), 'flushed');
  assert.deepEqual(page.browser.calls, [page.browser]);
});

test('a change that fails is over when the navigation that asked for it ends', async () => {
  const page = makePage();
  page.handler._handleNetworkEvent('Network.requestWillBeSent', { requestId: '1', navigationId: 'nav-1', url: 'http://c.test/a' }, 'mainframe-9');
  page.handler._handleNetworkEvent('Network.requestWillBeSent', { requestId: '2', navigationId: 'nav-2', url: 'http://c.test/f' }, 'subframe-1');
  page.changeStarts(1);
  goto(page);
  page.handler._onFrameNavigationEvent('navigationaborted', { frameId: 'subframe-1', navigationId: 'nav-2' }, 'subframe-1');
  await turns();
  assert.deepEqual(page.loads, [], 'another navigation ending ends no change');
  page.handler._handleNetworkEvent('Network.requestFailed', { requestId: '1', errorCode: 'NS_BINDING_ABORTED', navigationId: 'nav-1' }, 'mainframe-9');
  await turns();
  assert.equal(page.loads.length, 1);
});

test('a page closed, or whose process crashed, releases the wait and gives the element back', async () => {
  const page = makePage();
  page.changeStarts(1);
  goto(page);
  await turns();
  assert.deepEqual(page.loads, []);
  page.target.switchGate.dispose();
  await turns();
  assert.equal(page.loads.length, 1);
  assert.ok(!Object.hasOwn(page.browser, 'prepareToChangeRemoteness'));
  assert.equal(page.browser.listeners.get('DidChangeBrowserRemoteness').length, 0);
});

test('a change that replaces one in flight keeps the wait: the end of the first releases nothing', async () => {
  const page = makePage();
  page.changeStarts(1);
  goto(page);
  page.changeEnds();
  page.changeStarts(2);
  page.runTasks();
  await turns();
  assert.deepEqual(page.loads, []);
  page.changeEnds();
  page.runTasks();
  await turns();
  assert.equal(page.loads.length, 1);
});

for (const [command, load] of [['Page.goBack', 'goBack'], ['Page.goForward', 'goForward'], ['Page.reload', 'reload']]) {
  test(`${command} waits for the change in flight`, async () => {
    const page = makePage();
    page.changeStarts(1);
    const answer = page.handler[command]({});
    await turns();
    assert.deepEqual(page.loads, []);
    page.changeEnds();
    page.runTasks();
    await answer;
    assert.equal(page.loads.length, 1);
    assert.equal(page.loads[0][0], load);
  });
}

test('a load of a frame does not wait for the change of the top', () => {
  const page = makePage();
  const frame = page.context(page.top);
  page.changeStarts(1);
  page.handler['Page.navigate']({ frameId: 'subframe-' + frame.id, url: 'http://c.test/frame' });
  assert.deepEqual(page.loads, [['loadURI', frame.id, 'http://c.test/frame']]);
});
