// A window a page of a context asked for can reach the browser after the client closed that context: Firefox builds a
// popup on later turns, and the TabOpen arrives when BrowserContext.destroy() has already closed the pages it had. The
// tab listener then threw "cannot find context" (the context had left the registry) and the window stayed, alive with
// its content process; while destroy() was still waiting for the processes, the popup was instead made a page of the
// dying context that nothing would ever close. Such a popup is closed at once and no target is made of it.
//
// The real TargetRegistry and BrowserContext on the fakes of _engine.mjs.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { buildWorld } from './_engine.mjs';

const turns = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

async function contextWithAPage() {
  const world = buildWorld();
  const { engine, registry, PageTarget } = world;
  // No content process runs here to answer the viewport wait of a new page.
  PageTarget.prototype.updateViewportSize = async () => {};
  const context = registry.createBrowserContext(false);
  const window = await engine.openWindow();
  window.gBrowser.openTab(context.userContextId);
  const announced = [];
  registry.on(registry.constructor.Events.TargetCreated, target => announced.push(target));
  assert.equal(context.pages.size, 1);
  return { ...world, context, announced };
}

function assertClosed({ registry, context, announced }, popup) {
  assert.equal(popup.gBrowser.tabs.length, 0, 'the popup of the ended context is still open');
  assert.equal(context.pages.size, 0);
  assert.equal(announced.length, 0, 'the popup was announced');
  assert.equal(registry._browserToTarget.size, 0);
}

test('a popup that arrives after its context ended is closed, not announced', async () => {
  const world = await contextWithAPage();
  const { engine, context } = world;
  const popup = await engine.openWindow();
  await context.destroy();
  world.announced.length = 0;
  popup.gBrowser.openTab(context.userContextId);
  await turns();
  assertClosed(world, popup);
});

test('a popup that arrives while its context is ending is closed, not left as its page', async () => {
  const world = await contextWithAPage();
  const { engine, context } = world;
  const popup = await engine.openWindow();
  const destroyed = context.destroy();
  world.announced.length = 0;
  popup.gBrowser.openTab(context.userContextId);
  await destroyed;
  await turns();
  assertClosed(world, popup);
});

test('a popup of a live context is a page of it', async () => {
  const { engine, context } = await contextWithAPage();
  const popup = await engine.openWindow();
  popup.gBrowser.openTab(context.userContextId);
  await turns();
  assert.equal(popup.gBrowser.tabs.length, 1);
  assert.equal(context.pages.size, 2);
});
