// RULE: a key let go at an instant of a stroke reaches what a person had in front AT that instant, not when the command's
// turn comes (after the handler of the keydown, when a popup it opened is already in front). What came to the front is
// kept as ids, never as elements, so no closed window stays alive.
//
// The functions are the real ones, taken out of TargetRegistry.js and PageHandler.js, run against fakes of the windows,
// the mux and the clock.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = file => fs.readFileSync(path.join(JUGGLER, file), 'utf8').replace(/\r\n/g, '\n');
const registry = read('TargetRegistry.js');
const handler = read('protocol/PageHandler.js');

// The text of a method or a module function from its head to the brace that closes it.
function block(source, head, indent = '  ') {
  const at = source.indexOf('\n' + indent + head);
  assert.ok(at >= 0, head + ' is there');
  let depth = 0;
  for (let i = source.indexOf('{', source.indexOf(') {\n', at)); i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + head);
}

function client() {
  const world = {sent: [], time: 0, front: null};
  const Services = {focus: {get activeWindow() { return world.front; }}};
  const ChromeUtils = {now: () => world.time};
  const kept = registry.match(/^const FRONT_TURNS_KEPT = [^;\n]+;\nconst frontTurns = \[\];/m)[0];
  const module = new Function('Services', 'ChromeUtils', 'helper',
      'let lastPageActivatedByClient = null;\nlet globalTabAndWindowActivationChain = Promise.resolve();\n' +
      'const windowsThatSayNoActivation = new WeakSet();\nconst ACTIVATION_WAIT_MS = 1;\n' + kept + block(registry, 'function cameToFront(', '') +
      '\nconst target = () => ({' + ['isInFront()', 'pageInFront()', 'pageInFrontAt(', 'async activateAndRun(']
          .map(head => block(registry, head)).join(',\n') +
      '});\nreturn {target, cameToFront, frontTurns};')(Services, ChromeUtils, {awaitFirst: async () => true});
  const newHandler = new Function('tracePageHandler', 'return () => ({' +
      ["async ['Page.dispatchKeyEvent'](", '_keyBirth(', 'async _releaseBehind(', '_heldKey('].map(head => block(handler, head)).join(',\n') +
      '});')(() => {});
  const pages = {_browserIdToTarget: new Map(), _browserToTarget: new Map()};
  let ids = 0;

  world.frontTurns = module.frontTurns;
  world.give = window => { world.front = window; module.cameToFront(window); };
  // A window with one page, given the front at the current instant.
  world.open = name => {
    const browser = {browsingContext: {browserId: ++ids}};
    const tab = {linkedBrowser: browser};
    const window = {gBrowser: {selectedTab: tab, selectedBrowser: browser}, windowUtils: {jugglerKeyBirth: at => at}};
    window.focus = () => world.give(window);
    browser.documentGlobal = window;
    const target = module.target();
    Object.assign(target, {_tab: tab, _window: window, _registry: pages});
    pages._browserIdToTarget.set(ids, target);
    pages._browserToTarget.set(browser, target);
    const object = newHandler();
    Object.assign(object, {_isDragging: false, _keyRoots: new Map(), _pageTarget: target,
      // The plan of the client is the clock of this test.
      _passInputGate: async ({stroke, at}) => ({born: () => stroke ? at : null, birthToDeclare: () => 0}),
      _focusedRootId: () => name,
      _rootForInput: async () => name,
      _contentChannel: {mainRootId: () => name, sendTo: async (root, namespace, method, event) => {
        world.sent.push(name + ':' + event.type + (event.behind ? ':behind' : ''));
      }}});
    target.channel = () => object._contentChannel;
    const page = {window, browser, id: ids,
      key: (type, at) => object['Page.dispatchKeyEvent']({type, code: 'Enter', key: 'Enter', stroke: 's', at})};
    world.give(window);
    return page;
  };
  // The window closes, and what was in front before comes back.
  world.close = (page, back) => {
    pages._browserIdToTarget.delete(page.id);
    pages._browserToTarget.delete(page.browser);
    world.give(back.window);
  };
  return world;
}

// The keydown at 10 opens a popup that takes the front at 150; the keyup is decided after that.
async function popupOpenedByTheKeydown({releaseAt, closedAt}) {
  const world = client();
  world.time = 1;
  const opener = world.open('opener');
  world.time = 10;
  await opener.key('keydown', 10);
  world.time = 150;
  const popup = world.open('popup');
  if (closedAt) {
    world.time = closedAt;
    world.close(popup, opener);
  }
  world.time = 500;
  world.sent.length = 0;
  await opener.key('keyup', releaseAt);
  return world.sent;
}

test('let go before the popup had the front: the opener', async () => {
  assert.deepEqual(await popupOpenedByTheKeydown({releaseAt: 40}), ['opener:keyup']);
});

test('let go after the popup had the front: the popup', async () => {
  assert.deepEqual(await popupOpenedByTheKeydown({releaseAt: 410}), ['opener:keyup:behind', 'popup:keyup']);
});

test('let go after the popup closed: the opener', async () => {
  assert.deepEqual(await popupOpenedByTheKeydown({releaseAt: 410, closedAt: 300}), ['opener:keyup']);
});

test('two pages in two windows with their keys interleaved: each gets its own release', async () => {
  const world = client();
  world.time = 1;
  const a = world.open('a');
  const b = world.open('b');
  world.time = 10;
  await a.key('keydown', 10);
  world.time = 20;
  await b.key('keydown', 20);
  world.sent.length = 0;
  world.time = 30;
  await a.key('keyup', 30);
  world.time = 40;
  await b.key('keyup', 40);
  assert.deepEqual(world.sent, ['a:keyup', 'b:keyup']);
});

test('sixteen windows opened and closed leave only numbers', async () => {
  const world = client();
  const opener = world.open('opener');
  for (let i = 0; i < 16; i++) {
    world.time++;
    world.close(world.open('popup' + i), opener);
  }
  assert.equal(world.frontTurns.length, 16);
  for (const turn of world.frontTurns)
    assert.deepEqual(Object.values(turn).map(value => typeof value), ['number', 'number']);
});
