// RULE: with the engine active, the popup of the select dropdown has the `ignorekeys` of Windows ("shortcuts") and does not
// consume outside clicks (`consumeoutsideclicks` "false") on every platform: at its birth (StealthSelectWindowsPopup, one
// anchor call after the platform branch of SelectParent._createMenulist) and after its search field loses focus
// (StealthSelectIgnoreKeys, wrapping Mozilla's conditional).
//
// SelectParentHelper.onSearchBlur sets `ignorekeys` to "shortcuts" on Windows and to "false" elsewhere (a platform branch
// of Mozilla's JavaScript), after SelectParent._createMenulist gave the popup the Windows value at its birth. The handler is
// reachable for a select dropdown the engine drives: a list long enough to get a search field (the pref and the minimum
// of elements, SelectParentHelper.populate) has one, Juggler clicking away or sending a key blurs it, and the handler
// runs. The value is wrapped at its birth by StealthSelectIgnoreKeys (toolkit/modules/StealthSelectKeys.sys.mjs), which
// answers "shortcuts" when the process-wide `windowUtils.stealthEngineActive` of the most recent chrome window is true, and
// Mozilla's value otherwise (also when there is no window). The popup at its birth is given the Windows attributes by
// StealthSelectWindowsPopup, which does nothing with the engine off or with no window to ask.
//
// What this test does, from the tree and without a browser: it runs the real `onSearchBlur` and the platform branch of the
// real `_createMenulist` of SelectParent.sys.mjs with the real module, on popup stubs, on Linux, macOS and Windows, with the
// engine on and off; it also reads that the module is registered in toolkit/modules/moz.build. (The handlers are methods of
// a chrome module that imports XPCOM modules, so they are cut out of the file's text and run; that is the behaviour test
// the file allows.)
//
// Negative control: the handler as it was (Mozilla's expression alone) answers "false" with the engine on, on Linux; the
// popup as Mozilla builds it (the platform branch alone) has no `consumeoutsideclicks` and no `ignorekeys` on Linux.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { StealthSelectIgnoreKeys, StealthSelectWindowsPopup } from '../../toolkit/modules/StealthSelectKeys.sys.mjs';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const actor = fs.readFileSync(path.join(TREE, 'toolkit/actors/SelectParent.sys.mjs'), 'utf8');

// The module reads the predicate from the most recent chrome window of the process, through the system global `Services`.
function setEngine(engineActive, {noWindow = false} = {}) {
  globalThis.Services = {
    wm: {getMostRecentWindow: () => noWindow ? null : {windowUtils: {stealthEngineActive: engineActive}}},
  };
}

// The text of a method, from its head to the brace that closes it.
function methodText(code, head) {
  const at = code.search(head);
  assert.ok(at >= 0, 'the method ' + head + ' is in the file');
  let depth = 0;
  for (let i = code.indexOf('{', at); i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + head);
}
const blurText = code => methodText(code, /^  onSearchBlur\(event\) \{/m);
const birthText = code => methodText(code, /^  _createMenulist\(\) \{/m);

// The value `ignorekeys` gets when the search field blurs, for a platform and an engine state.
function ignorekeysAfterBlur(code, platform, engineActive, {noWindow = false} = {}) {
  const make = new Function('AppConstants', 'StealthSelectIgnoreKeys', 'return {\n' + blurText(code) + '\n};');
  const handler = make({platform}, StealthSelectIgnoreKeys);
  const attributes = {};
  const popup = {
    setAttribute: (name, value) => { attributes[name] = value; },
  };
  setEngine(engineActive, {noWindow});
  handler.onSearchBlur({target: {closest: () => popup}});
  return attributes.ignorekeys;
}

// The attributes the popup has after the platform branch and the anchor of _createMenulist, cut out of the file's text and
// run on a popup stub.
function popupAttributes(code, platform, engineActive, {noWindow = false} = {}) {
  const text = birthText(code);
  const branch = text.slice(text.indexOf('popup.setAttribute("level", "parent");'),
                            text.indexOf('let container ='));
  const attributes = {};
  const popup = {
    setAttribute: (name, value) => { attributes[name] = value; },
    toggleAttribute: (name, value) => { attributes[name] = value; },
  };
  const run = new Function('AppConstants', 'SelectParentHelper', 'StealthSelectWindowsPopup', 'popup', branch);
  setEngine(engineActive, {noWindow});
  run({platform}, {disableMacNativeMenu: () => false}, StealthSelectWindowsPopup, popup);
  return attributes;
}

test('with the engine on, the search field blur gives shortcuts on every platform', () => {
  for (const platform of ['win', 'linux', 'macosx'])
    assert.equal(ignorekeysAfterBlur(actor, platform, true), 'shortcuts', platform);
});

test('with the engine off, Mozilla\'s value stays: "shortcuts" on Windows, "false" elsewhere', () => {
  assert.equal(ignorekeysAfterBlur(actor, 'win', false), 'shortcuts');
  assert.equal(ignorekeysAfterBlur(actor, 'linux', false), 'false');
  assert.equal(ignorekeysAfterBlur(actor, 'macosx', false), 'false');
});

test('with no window to ask, the search field blur keeps Mozilla\'s value', () => {
  assert.equal(ignorekeysAfterBlur(actor, 'win', true, {noWindow: true}), 'shortcuts');
  assert.equal(ignorekeysAfterBlur(actor, 'linux', true, {noWindow: true}), 'false');
});

test('with the engine on, the popup at its birth has the attributes of Windows on every platform', () => {
  for (const platform of ['win', 'linux', 'macosx']) {
    const attributes = popupAttributes(actor, platform, true);
    assert.equal(attributes.consumeoutsideclicks, 'false', platform);
    assert.equal(attributes.ignorekeys, 'shortcuts', platform);
  }
});

test('with the engine off, or no window, the popup at its birth is Mozilla\'s: the attributes on Windows only', () => {
  for (const [engineActive, noWindow] of [[false, false], [true, true]]) {
    const win = popupAttributes(actor, 'win', engineActive, {noWindow});
    assert.equal(win.consumeoutsideclicks, 'false');
    assert.equal(win.ignorekeys, 'shortcuts');
    for (const platform of ['linux', 'macosx']) {
      const attributes = popupAttributes(actor, platform, engineActive, {noWindow});
      assert.equal(attributes.consumeoutsideclicks, undefined, platform);
      assert.equal(attributes.ignorekeys, undefined, platform);
    }
  }
});

test('the module is registered, and each hook has the shape of its form', () => {
  const build = fs.readFileSync(path.join(TREE, 'toolkit/modules/moz.build'), 'utf8');
  assert.match(build, /EXTRA_JS_MODULES \+= \["StealthSelectKeys\.sys\.mjs"\]/);
  assert.match(actor, /import \{ StealthSelectIgnoreKeys, StealthSelectWindowsPopup \} from "resource:\/\/gre\/modules\/StealthSelectKeys\.sys\.mjs";/);
  // The wrap passes no local of Mozilla's function: only Mozilla's conditional, unchanged.
  assert.match(blurText(actor), /StealthSelectIgnoreKeys\(AppConstants\.platform == "win" \? "shortcuts" : "false"\)/);
  // The anchor is one call right after the platform branch, and it passes the popup.
  assert.match(birthText(actor), /\} else if \(SelectParentHelper\.disableMacNativeMenu\(\)\) \{\n      popup\.toggleAttribute\("nonnative", true\);\n    \}\n    StealthSelectWindowsPopup\(popup\);  \/\/ STEALTH-HOOK\(automation\/input\)\n/);
});

test('negative control: the handler as it was answers "false" on Linux with the engine on', () => {
  const old = actor.replace('StealthSelectIgnoreKeys(AppConstants.platform == "win" ? "shortcuts" : "false")  // STEALTH-HOOK(automation/input)',
                            'AppConstants.platform == "win" ? "shortcuts" : "false"');
  assert.notEqual(old, actor);
  assert.equal(ignorekeysAfterBlur(old, 'linux', true), 'false');
});

test('negative control: the popup as Mozilla builds it has no attributes on Linux with the engine on', () => {
  const old = actor.replace('    StealthSelectWindowsPopup(popup);  // STEALTH-HOOK(automation/input)\n', '');
  assert.notEqual(old, actor);
  const attributes = popupAttributes(old, 'linux', true);
  assert.equal(attributes.consumeoutsideclicks, undefined);
  assert.equal(attributes.ignorekeys, undefined);
});
