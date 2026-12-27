// A tab closed while its window was still loading has no browsing context any
// more. The viewport work that waited for the window then read one anyway, and
// the tab listener does not wait for it: that was an unhandled rejection in
// the parent.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8').replace(/\r\n/g, '\n');

// A method of PageTarget, as a function of its own.
function method(signature, scope = {}) {
  const at = source.indexOf(`\n  ${signature} {\n`);
  assert.notEqual(at, -1, `${signature} is gone from TargetRegistry.js`);
  const text = source.slice(at, source.indexOf('\n  }\n', at) + 4).trim();
  const isAsync = text.startsWith('async ');
  const body = isAsync ? text.slice('async '.length) : text;
  const name = body.slice(0, body.indexOf('('));
  return new Function(...Object.keys(scope),
      `return ({ ${isAsync ? 'async ' : ''}${body} }).${name};`)(...Object.values(scope));
}

const closed = () => ({ _linkedBrowser: { browsingContext: null }, _browserContext: {} });

test('the scale override of a closed tab does nothing', () => {
  const updateDPPXOverride = method('updateDPPXOverride(browsingContext = undefined)');
  assert.doesNotThrow(() => updateDPPXOverride.call(closed()));
});

test('the viewport of a tab closed while its window loaded is not set', async () => {
  const updateViewportSize = method('async updateViewportSize()', { waitForWindowReady: async () => {} });
  const target = closed();
  target.updateDPPXOverride = () => assert.fail('the scale of a closed tab was written');
  await updateViewportSize.call(target);
});
