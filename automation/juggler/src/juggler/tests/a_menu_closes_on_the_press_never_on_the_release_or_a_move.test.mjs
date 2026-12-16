// RULE: the menus of the browser chrome (context menu, autocomplete list, select dropdown) are closed by the PRESS of a
// button, as the platform's own rollup does, and by the engine's door, never by Juggler's own code and never by the
// release of a button or by a move.
//
// Windows rolls popups up on WM_LBUTTONDOWN, WM_RBUTTONDOWN and WM_MBUTTONDOWN (nsWindow::DealWithPopups); the release
// of a button and a move reach no rollup. A Juggler click is a press then a release; the parent opens the select
// dropdown for the press (Forms:ShowDropDown), and a release that closed menus first closed the popup the click had
// just opened. Juggler used to close the popups itself (ensureContextMenuClosed) before it forwarded a press; the
// door now runs the decision of DealWithPopups (dom/base/StealthJugglerRollup.h), which consumes a left press on the
// anchor of the select dropdown, closes the popup for a press outside and reaches the page.
//
// What this test reads, from the tree and without a browser: the mouse path and the wheel path of PageHandler.js close
// no popup themselves (no hidePopup, no ensureContextMenuClosed), TargetRegistry.js has no such method, the door asks
// the rollup only for a press (the type "mousedown" is the flag of the call), and the rollup of the door returns before
// its Rollup call when the event is not a press.
//
// Negative control: the handler as it was (the guarded call on the press) is found by the first check, and a door that
// rolls up on every type of event by the last.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = file => fs.readFileSync(path.join(TREE, file), 'utf8');
const handler = read('juggler/protocol/PageHandler.js');
const registry = read('juggler/TargetRegistry.js');
const door = read('dom/base/StealthJugglerInput.h');
const rollup = read('dom/base/StealthJugglerRollup.h');
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/(^|[^:])\/\/[^\n]*/gm, '$1');

// The text of a method, from its name to the brace that closes it.
function methodText(code, name) {
  const at = code.search(new RegExp('^  (?:async )?' + name + '[(]', 'm'));
  assert.ok(at >= 0, name + ' is a method');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced method ' + name);
}

// '' when Juggler closes no popup itself on the mouse and the wheel; else what is wrong.
function jugglerClosesNoPopup(code) {
  for (const name of ['_dispatchMouseEvent', '_dispatchWheelEvent']) {
    const method = strip(methodText(code, name));
    if (/ensureContextMenuClosed/.test(method))
      return name + ' calls ensureContextMenuClosed';
    if (/hidePopup/.test(method))
      return name + ' hides a popup';
  }
  return '';
}

// '' when the door rolls popups up for a press only; else what is wrong.
function doorRollsUpOnThePressOnly(doorCode, rollupCode) {
  const call = /StealthJugglerMouseRollup\(\s*nsIWidget::GetActiveRollupListener\(\),\s*([^,]+),/.exec(strip(doorCode));
  if (!call)
    return 'the door does not call StealthJugglerMouseRollup';
  if (call[1].trim() !== 'aType.EqualsLiteral("mousedown")')
    return 'the flag of the call is ' + call[1].trim() + ', not the type "mousedown"';
  const body = strip(rollupCode);
  const fn = body.slice(body.indexOf('inline StealthMouseRollup StealthJugglerMouseRollup'));
  const early = fn.search(/if \(!aIsPress[^)]*\)\s*\{\s*return result;/);
  const rolls = fn.search(/aListener->Rollup\(/);
  if (early < 0)
    return 'the rollup does not return early for an event that is not a press';
  if (rolls < 0 || early > rolls)
    return 'the Rollup call comes before the return for an event that is not a press';
  return '';
}

test('Juggler closes no popup on the press, the release, a move or the wheel: its mouse and wheel paths have no closing call', () => {
  assert.equal(jugglerClosesNoPopup(handler), '');
  assert.doesNotMatch(registry, /ensureContextMenuClosed/);
  assert.doesNotMatch(handler, /ensureContextMenuClosed/);
});

test('the door asks the rollup for a press only, and the rollup returns before its Rollup call for any other event', () => {
  assert.equal(doorRollsUpOnThePressOnly(door, rollup), '');
});

test('negative control: the handler that closed popups itself, and a door that rolls up on every type, are found', () => {
  const closing = handler.replace("      if (!page.contains(x, y)) {",
      "      if (type === 'mousedown')\n        this._pageTarget.ensureContextMenuClosed();\n      if (!page.contains(x, y)) {");
  assert.notEqual(closing, handler);
  assert.match(jugglerClosesNoPopup(closing), /_dispatchMouseEvent calls ensureContextMenuClosed/);
  const hiding = handler.replace("      if (!page.contains(x, y)) {",
      "      this._pageTarget.contextMenu.hidePopup();\n      if (!page.contains(x, y)) {");
  assert.match(jugglerClosesNoPopup(hiding), /hides a popup/);
  assert.match(doorRollsUpOnThePressOnly(door.replace('aType.EqualsLiteral("mousedown"),', 'true,'), rollup), /not the type "mousedown"/);
  assert.match(doorRollsUpOnThePressOnly(door, rollup.replace(/if \(!aIsPress \|\| !outsideTheSameType\) \{\s*return result;\s*\}/, '')), /does not return early/);
});
