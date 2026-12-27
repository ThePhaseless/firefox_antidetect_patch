// Page.scrollIntoViewIfNeeded, loaded the way the content process loads
// PageAgent.js, on a node as far as the command reads it.
//
// Whether the node is already in full view, and what has to scroll for it to
// be, is Gecko's own answer (PresShell::ScrollFrameIntoView, through the
// chrome-only component in juggler/scroll): it walks every box that clips the
// node, the containers that scroll as well as the viewports. The command only
// says which node and which rect of it, in client coordinates. It asks the
// engine every time and decides nothing itself: a decision made here from the
// viewports alone left a node hidden by a scrolling container where it was,
// and a click on it ran out of time.
//
// What the engine then does to the page is what a page sees, and is measured
// from a page in the client's end-to-end tests.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

const asked = [];
const engine = {
  scrollIntoViewIfNeeded(element, hasRect, x, y, width, height) {
    asked.push({ element, hasRect, rect: [x, y, width, height] });
  },
};

class Helper {}
const { PageAgent } = load('content/PageAgent.js', {
  Components: { interfaces: {}, results: {}, utils: {} },
  Cc: new Proxy({}, { get: () => ({ getService: () => engine }) }),
  ChromeUtils: { importESModule: () => ({ Helper, NetUtil: {}, setTimeout }) },
  dump: () => {},
}, ['PageAgent']);

const BOX = { top: 3000, bottom: 3040, left: 10, right: 200, x: 10, y: 3000, width: 190, height: 40 };

function element({ rendered = true, connected = true } = {}) {
  return {
    nodeType: 1, isConnected: connected,
    getClientRects: () => rendered ? [BOX] : [],
    getBoundingClientRect: () => BOX,
    scrollIntoView() { throw new Error('the page is scrolled by the engine component'); },
  };
}

function command(node) {
  asked.length = 0;
  const agent = Object.create(PageAgent.prototype);
  agent._frameTree = { frame: () => ({ unsafeObject: () => node }) };
  return rect => agent._scrollIntoViewIfNeeded({ objectId: 'o', frameId: 'f', rect });
}

test('without a rect the engine is asked for the element as a whole', async () => {
  const el = element();
  await command(el)();
  assert.equal(asked.length, 1);
  assert.equal(asked[0].element, el);
  assert.equal(asked[0].hasRect, false);
});

test('a point is a rect of size 0 in the box of the node', async () => {
  const el = element();
  await command(el)({ x: 95, y: 20, width: 0, height: 0 });
  assert.equal(asked.length, 1);
  assert.equal(asked[0].hasRect, true);
  assert.deepEqual(asked[0].rect, [105, 3020, 0, 0]);
});

test('a text node is asked for as its box inside its parent', async () => {
  const parent = element();
  const text = {
    nodeType: 3, isConnected: true, parentElement: parent,
    ownerDocument: {
      createRange: () => ({
        selectNode() {},
        getClientRects: () => [BOX],
        getBoundingClientRect: () => BOX,
      }),
    },
  };
  await command(text)();
  assert.equal(asked[0].element, parent);
  assert.equal(asked[0].hasRect, true);
  assert.deepEqual(asked[0].rect, [10, 3000, 190, 40]);
});

test('a node with no layout says so and the engine is not asked', async () => {
  await assert.rejects(command(element({ rendered: false }))(), /Node does not have a layout object/);
  assert.equal(asked.length, 0);
});

test('a detached node says so and the engine is not asked', async () => {
  await assert.rejects(command(element({ connected: false }))(), /Node is detached from document/);
  assert.equal(asked.length, 0);
});
