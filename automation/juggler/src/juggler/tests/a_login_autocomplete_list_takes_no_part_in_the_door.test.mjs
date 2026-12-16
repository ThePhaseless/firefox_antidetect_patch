// RULE: the door (dom/base/StealthJugglerRollup.h, StealthPopupTakesPart) lets a popup take part in Juggler's input path
// only when the PAGE opened it: a menu (the select dropdown, the page's context menu). The panels of the browser's own UI
// never take part, and that includes the autocomplete list (#PopupAutoComplete, type "autocomplete-richlistbox"), which
// Firefox opens on its own when a login field takes the focus (LoginManagerChild.sys.mjs #onUsernameFocus -> showPopup).
// Where it took part, a click on the page element under the list went to the popup widget and landed on its first row,
// the warning of an insecure login, which opens a tab. Stock Playwright sends the press to the page through the list, as
// through the doorhanger. The rollup of the panel still runs on a press (Mozilla closes the list); only the inside test
// and the consume leave the panel out.
//
// What this test does, from the tree and without a browser: it reads the decision (StealthPopupTakesPart) out of the
// header, checks that it answers by the popup's type alone and for a menu only, and that the door's reading of a frame
// (StealthFrameTakesPart, StealthJugglerInput.h) does not read the type attribute of a panel to let it in.
//
// Negative control: the decision as it was (a panel whose type begins with "autocomplete" takes part, read from the type
// attribute) fails the same checks; see the last test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '../..');
const rollup = fs.readFileSync(path.join(ROOT, 'dom/base/StealthJugglerRollup.h'), 'utf8');
const input = fs.readFileSync(path.join(ROOT, 'dom/base/StealthJugglerInput.h'), 'utf8');

const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/.*$/gm, '');

function functionBody(code, signature) {
  const code2 = strip(code);
  const at = code2.indexOf(signature);
  if (at < 0) return null;
  const open = code2.indexOf('{', at);
  let depth = 0;
  for (let i = open; i < code2.length; i++) {
    if (code2[i] === '{') depth++;
    else if (code2[i] === '}' && --depth === 0) return code2.slice(open + 1, i);
  }
  return null;
}

// '' when the decision is right, else what is wrong with it.
function problems(rollupCode, inputCode) {
  const decision = functionBody(rollupCode, 'inline bool StealthPopupTakesPart(');
  if (decision === null) return 'StealthPopupTakesPart is not in the header';
  if (/autocomplete|aTypeAttr|StringBeginsWith/.test(decision)) return 'the decision lets a panel in by its type attribute';
  if (!/^\s*return aType == widget::PopupType::Menu;\s*$/.test(decision)) return 'the decision is not "a menu takes part, nothing else"';
  const frame = functionBody(inputCode, 'static bool StealthFrameTakesPart(');
  if (frame === null) return 'StealthFrameTakesPart is not in the door';
  if (/nsGkAtoms::type|GetAttr/.test(frame)) return 'the door reads the type attribute of the popup';
  return '';
}

test('only a menu takes part in the input path: a panel never does, whatever its type attribute', () => {
  assert.equal(problems(rollup, input), '');
});

test('the press outside still runs the rollup of a panel that takes no part (Mozilla closes the list)', () => {
  const body = functionBody(rollup, 'inline StealthMouseRollup StealthJugglerMouseRollup(');
  assert.ok(body, 'StealthJugglerMouseRollup is in the header');
  assert.match(body, /aListener->Rollup\(rollupOptions/);
  assert.match(body, /consume && aButton != 2 && aGeometryOf\(popup\)\.mTakesPart/);
});

test('control: the decision as it was fails the checks', () => {
  const old = rollup.replace(
    /inline bool StealthPopupTakesPart\(widget::PopupType aType\) \{\s*return aType == widget::PopupType::Menu;\s*\}/,
    `inline bool StealthPopupTakesPart(widget::PopupType aType, const nsAString& aTypeAttr) {
  switch (aType) {
    case widget::PopupType::Menu:
      return true;
    case widget::PopupType::Panel:
      return StringBeginsWith(aTypeAttr, u"autocomplete"_ns);
    default:
      return false;
  }
}`);
  assert.notEqual(old, rollup, 'the old text replaced the decision');
  assert.match(problems(old, input), /type attribute/);
  const oldDoor = input.replace(
    /static bool StealthFrameTakesPart\(nsMenuPopupFrame\* aFrame\) \{[\s\S]*?\n\}/,
    `static bool StealthFrameTakesPart(nsMenuPopupFrame* aFrame) {
  nsAutoString typeAttr;
  aFrame->GetContent()->AsElement()->GetAttr(nsGkAtoms::type, typeAttr);
  return mozilla::StealthPopupTakesPart(aFrame->GetPopupType(), typeAttr);
}`);
  assert.notEqual(oldDoor, input);
  assert.match(problems(rollup, oldDoor), /reads the type attribute/);
});
