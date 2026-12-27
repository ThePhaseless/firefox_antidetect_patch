// A tab whose content process crashed is closed once the client is told.
//
// Disposing the target is not enough: a tab that stays keeps its memory until the browser exits and no command
// reaches it. The exception is the only window of a persistent context, where closing it would quit the browser.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { load } from './_engine.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

// The real TargetRegistry.js with the platform around it stubbed; `windows` is what Services.wm lists.
function registry(windows) {
  return load('TargetRegistry.js', {
    Components: { results: {}, interfaces: {}, utils: {} },
    Ci: {}, Cc: {},
    Services: {
      obs: { addObserver() {}, removeObserver() {} },
      ppmm: { sharedData: { has: () => false, delete() {}, flush() {} } },
      wm: { getEnumerator: type => (type === 'navigator:browser' ? windows : []) },
    },
    ChromeUtils: { generateQI: () => () => {}, importESModule: () => new Proxy({}, { get: () => class { static releaseWindow() {} } }) },
    dump: () => {},
  }, ['TargetRegistry', 'PageTarget']);
}

const REMOVED = [true, { skipPermitUnload: true }];

// A page with `tabs` tabs in one of `windows` windows: the real closeCrashedTab, after the real dispose when asked.
function closeCrashed({ survivesLastWindow, tabs = 1, windows = 1, disposeFirst = false }) {
  const { PageTarget } = registry(Array.from({ length: windows }, () => ({})));
  const removed = [];
  const tab = {};
  const target = Object.assign(Object.create(PageTarget.prototype), {
    // a cursor overlay and a live screencast, so that dispose runs those branches too
    _stealthCursor: {},
    _screencastInfo: {},
    stopScreencast() {},
    _registry: {
      _survivesLastWindow: survivesLastWindow,
      _browserToTarget: new Map(), _browserIdToTarget: new Map(), _rootActors: new Map(),
      emit() {},
    },
    _browserContext: { pages: new Set(), userContextId: 0 },
    _contentMux: { rootIds: () => [], disposeRoot() {} },
    _eventListeners: [],
    _crossProcessCookieKey: () => 'cookies',
    _browserId: 1,
    _linkedBrowser: {},
    _window: {},
    _tab: tab,
    _gBrowser: {
      tabs: Array.from({ length: tabs }, (_, i) => (i ? {} : tab)),
      removeTab: (removedTab, options) => removed.push([removedTab === tab, { ...options }]),
    },
  });
  if (disposeFirst) {
    const read = () => [target._window, target._tab, target._linkedBrowser, target._gBrowser];
    const before = read();
    target.dispose();
    read().forEach((value, i) => assert.equal(value, before[i]));
  }
  target.closeCrashedTab();
  return removed;
}

test('only a browser that does not survive its last window keeps the tab', () => {
  assert.deepEqual(closeCrashed({ survivesLastWindow: false }), []);
  assert.deepEqual(closeCrashed({ survivesLastWindow: true }), [REMOVED]);
  // another tab or another window keeps the browser alive
  assert.deepEqual(closeCrashed({ survivesLastWindow: false, tabs: 2 }), [REMOVED]);
  assert.deepEqual(closeCrashed({ survivesLastWindow: false, windows: 2 }), [REMOVED]);
});

test('disposing a target leaves the window, the tab and the browser that closeCrashedTab reads right after', () => {
  assert.deepEqual(closeCrashed({ survivesLastWindow: true, disposeFirst: true }), [REMOVED]);
  assert.deepEqual(closeCrashed({ survivesLastWindow: false, disposeFirst: true }), []);
});

// Single entry: Juggler builds the registry in one place, and the flag is its -silent, which holds the browser in
// the last-window-closing survival area.
test('the only registry Juggler builds takes survivesLastWindow from -silent', () => {
  const juggler = fs.readFileSync(path.join(JUGGLER, 'components/Juggler.js'), 'utf8')
      .replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');
  assert.deepEqual(juggler.match(/new TargetRegistry\([^)]*\)/g),
      ['new TargetRegistry({ survivesLastWindow: this._silent })']);
});
