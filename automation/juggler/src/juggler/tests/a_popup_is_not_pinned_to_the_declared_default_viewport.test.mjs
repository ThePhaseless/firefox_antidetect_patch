// A popup that names no size (window.open with 'popup', or only a position)
// was pinned to the context's default viewport. When the wrapper's session had
// no viewport of the user's, that default is the one the core declares for the
// MAIN window, so the popup read the main window's cells where a real Firefox
// sizes the popup from its own window.
//
// Browser.setDefaultViewport now says, in `isDeclaredDefault`, whether the
// viewport is only that declaration. Then a popup is not pinned to it and a tab
// still is. A viewport the client chose pins a popup that named no size, as
// upstream Juggler does, and a popup that named a size skips the pin when it
// opens, as before (the explicit-size flag).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8');
const source = read('TargetRegistry.js');
const protocol = read('protocol/Protocol.js');
// The code, not the comments that explain it.
const code = source.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

const MINIMAL_POPUP = (1 << 3) | (1 << 14) | (1 << 10) | (1 << 12);
const CHROME_ALL = (1 << 3) | (1 << 5) | (1 << 10);
const Ci = { nsIWebBrowserChrome: { CHROME_MINIMAL_POPUP: MINIMAL_POPUP } };

function fn(name) {
  const m = source.match(new RegExp(String.raw`function ${name}\([^)]*\) \{[\s\S]*?\n\}`));
  assert.ok(m, `${name} is gone from TargetRegistry.js`);
  return new Function('Ci', `${m[0]}; return ${name};`)(Ci);
}

const declared = { width: 1920, height: 947 };
const chosen = { width: 1280, height: 720 };

// What updateViewportSize decides for a popup or a tab, under a context
// whose default viewport is `declaredDefault` or the client's own.
function pinFor({ isPopup, isDeclaredDefault, pageSize }) {
  const pin = fn('pinnedViewportSize');
  return pin(false, pageSize, declared, isPopup && isDeclaredDefault);
}

test('a popup is told from a tab by the minimal-popup chrome flags', () => {
  const isPopupWindow = fn('isPopupWindow');
  assert.equal(isPopupWindow(MINIMAL_POPUP), true);
  assert.equal(isPopupWindow(MINIMAL_POPUP | (1 << 1)), true, 'the explicit-size bit does not hide a popup');
  assert.equal(isPopupWindow(CHROME_ALL), false);
  assert.equal(isPopupWindow(0), false);
});

test('with the declared default, a popup is not pinned and a tab is', () => {
  assert.equal(pinFor({ isPopup: true, isDeclaredDefault: true }), undefined);
  assert.equal(pinFor({ isPopup: false, isDeclaredDefault: true }), declared);
});

test('with a viewport the client chose, a popup that named no size is pinned as upstream does', () => {
  assert.equal(pinFor({ isPopup: true, isDeclaredDefault: false }), declared);
  assert.equal(pinFor({ isPopup: false, isDeclaredDefault: false }), declared);
});

test('a size the client set on the page itself pins it in both cases', () => {
  assert.equal(pinFor({ isPopup: true, isDeclaredDefault: true, pageSize: chosen }), chosen);
  assert.equal(pinFor({ isPopup: true, isDeclaredDefault: false, pageSize: chosen }), chosen);
});

test('updateViewportSize gives the pin the popup state and the declaration of the context', () => {
  const body = code.match(/async updateViewportSize\(\) \{[\s\S]*?\n {2}\}/);
  assert.ok(body, 'updateViewportSize not found');
  assert.match(body[0],
      /pinnedViewportSize\([^;]*this\._isPopup && this\._browserContext\.defaultViewportIsDeclared\)/);
});

test('the tab listener tells the target whether its window is a popup', () => {
  assert.match(code, /const isPopup = !!appWindow && isPopupWindow\(appWindow\.chromeFlags\);/);
  assert.match(code, /new PageTarget\(this, window, tab, browserContext, openerTarget, isPopup\)/);
  assert.match(code, /this\._isPopup = isPopup;/);
});

test('a popup that named a size still skips the pin when it opens', () => {
  assert.match(code, /if \(!hasExplicitSize\)\s*target\.updateViewportSize\(\);/);
});

test('setDefaultViewport keeps the declaration, and a new default replaces it', () => {
  const body = code.match(/async setDefaultViewport\(viewport\) \{[\s\S]*?\n {2}\}/);
  assert.ok(body, 'setDefaultViewport not found');
  assert.match(body[0], /this\.defaultViewportIsDeclared = !!\(viewport && viewport\.isDeclaredDefault\);/);
  assert.match(code, /this\.defaultViewportIsDeclared = false;/, 'a context starts with a viewport that is not declared');
});

test('the protocol accepts the declaration on the default viewport only', () => {
  const m = protocol.match(/pageTypes\.Viewport = \{[\s\S]*?\n\};/);
  assert.ok(m, 'pageTypes.Viewport not found');
  assert.match(m[0], /isDeclaredDefault: t\.Optional\(t\.Boolean\)/);
});
