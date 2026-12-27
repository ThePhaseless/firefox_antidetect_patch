// RULE: a page that resizes its popup gets the window it asked for, also after the client set a viewport: the parent
// says it (StealthWindowOrigin.h) before the window is resized, and Juggler releases the pinned <browser> until the
// client sets a viewport again. Left pinned, window.resizeTo(520, 430) changed the window and not the content, and the
// page read an outer size that was not the one it asked for.
//
// What this test does, from the tree and without a browser: it reads TargetRegistry.js and StealthWindowOrigin.h.
// What a page reads is the wrapper's end-to-end test.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = file => fs.readFileSync(path.join(TREE, file), 'utf8');
const TOPIC = 'stealth-popup-resized-by-page';

test('the parent says it for both kinds of resize', () => {
  const header = read('dom/ipc/StealthWindowOrigin.h');
  assert.match(header, new RegExp(`"${TOPIC}"`));
  assert.equal(header.match(/TellResizedByPage\(top\);/g)?.length, 2);
});

test('Juggler releases the pinned viewport and the client takes it again', () => {
  const registry = read('juggler/TargetRegistry.js');
  assert.ok(registry.includes(`helper.addObserver(this._onPopupResizedByPage.bind(this), '${TOPIC}')`));
  assert.match(registry, /_onPopupResizedByPage\(subject, topic, browserId\) \{[\s\S]*?this\._releaseViewport\(\);/);
  assert.match(registry, /const viewportSize = this\._resizedByPage \? undefined :\s*pinnedViewportSize\(/);
  assert.match(registry, /async setViewportSize\(viewportSize\) \{[\s\S]*?this\._resizedByPage = false;/);
});

// The text of the method `name` of the class, by matching its braces.
function methodText(code, name) {
  const at = code.search(new RegExp('^  ' + name + '[(]', 'm'));
  assert.ok(at >= 0, name + ' is a method');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + name);
}

// Two pages driven together, each with its popup: every page target hears every notice, and only the one named by the
// browser id of the notice lets its viewport go.
test('a popup that resizes itself releases its own pinned viewport, not another page\'s', () => {
  const registry = read('juggler/TargetRegistry.js');
  const make = new Function('return {\n' + methodText(registry, '_onPopupResizedByPage') + '\n};');
  const targets = [1, 2, 3, 4].map(browserId => {
    const target = make();
    Object.assign(target, {_browserId: browserId, _resizedByPage: false, released: 0,
      _releaseViewport() { this.released++; }});
    return target;
  });
  // 1 is page A, 2 its popup, 3 page B, 4 the popup of B.
  for (const target of targets)
    target._onPopupResizedByPage(null, TOPIC, '2');
  assert.deepEqual(targets.map(t => t.released), [0, 1, 0, 0]);
  assert.deepEqual(targets.map(t => t._resizedByPage), [false, true, false, false]);
});

// A request for the size the popup has already is no resize: no notice, and the pinned viewport stays.
test('a request for the size the popup already has says nothing', () => {
  const header = read('dom/ipc/StealthWindowOrigin.h');
  const calls = [...header.matchAll(/TellResizedByPage\(top\);/g)];
  assert.equal(calls.length, 2);
  for (const call of calls) {
    const before = header.slice(0, call.index);
    const guard = before.lastIndexOf('if (resized != ');
    assert.ok(guard >= 0, 'the call is under the size comparison');
    const between = before.slice(guard);
    assert.equal(between.match(/\{/g).length - (between.match(/\}/g)?.length ?? 0), 1, 'directly in that block');
  }
});
