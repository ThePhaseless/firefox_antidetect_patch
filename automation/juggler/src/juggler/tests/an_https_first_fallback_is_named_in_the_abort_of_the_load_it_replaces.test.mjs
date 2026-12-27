// HTTPS-First ends a load it upgraded and starts the address over in http: the abort of the first names the second.
//
// On a site that speaks only http, `goto` raised NS_BINDING_ABORTED: Firefox tries https first and then falls back to
// http with a NEW navigation, and nothing said the two were one. The engine knows (DocumentLoadListener::
// MaybeHandleLoadErrorWithURIFixup, HTTPS-First branch) and tells the parent; the registry puts the id of the new
// navigation in the abort of the old one. It never compares addresses.
//
// Run: node --test juggler/tests/an_https_first_fallback_is_named_in_the_abort_of_the_load_it_replaces.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const TREE = path.join(ROOT, '..');
const read = (...parts) => fs.readFileSync(path.join(...parts), 'utf8');

const scope = {};
vm.createContext(scope);
vm.runInContext(read(ROOT, 'FrameNavigations.js').replace(/^export /gm, '') + '\n;globalThis.__n = FrameNavigations;', scope);
const FrameNavigations = scope.__n;

const MAIN = 'mainframe-1';
const URL_HTTPS = 'https://only-http.test/';
const URL_HTTP = 'http://only-http.test/';

function setup() {
  const events = [];
  const registry = new FrameNavigations((name, payload) => events.push([name, { ...payload }]));
  return { registry, events };
}
const aborted = events => events.filter(([name]) => name === 'navigationaborted').map(([, payload]) => payload);

test('the abort of the upgraded load names the fallback, told before or after the fallback starts', () => {
  for (const fallbackStartsFirst of [false, true]) {
    const { registry, events } = setup();
    registry.onDocumentRequest(MAIN, 'nav-1', URL_HTTPS);
    registry.onHttpsFirstFallback(MAIN, 'nav-1', 'nav-2');
    if (fallbackStartsFirst)
      registry.onContentNavigationStarted(MAIN, 'nav-2');
    registry.onDocumentRequestFailed(MAIN, 'nav-1', 'NS_BINDING_ABORTED');
    assert.deepEqual(aborted(events), [{ frameId: MAIN, navigationId: 'nav-1', errorText: 'NS_BINDING_ABORTED', httpsFirstFallbackNavigationId: 'nav-2' }]);
  }
});

test('a navigation the engine did not fall back from aborts with no such field, whatever its address', () => {
  const { registry, events } = setup();
  registry.onDocumentRequest(MAIN, 'nav-1', URL_HTTPS);
  registry.onDocumentRequest(MAIN, 'nav-2', URL_HTTP);
  registry.onDocumentRequestFailed(MAIN, 'nav-1', 'NS_BINDING_ABORTED');
  assert.deepEqual(aborted(events), [{ frameId: MAIN, navigationId: 'nav-1', errorText: 'NS_BINDING_ABORTED' }]);
});

test('a frame that is forgotten keeps no fallback', () => {
  const { registry, events } = setup();
  registry.onHttpsFirstFallback(MAIN, 'nav-1', 'nav-2');
  registry.forget(MAIN);
  registry.onDocumentRequest(MAIN, 'nav-1', URL_HTTPS);
  registry.onDocumentRequestFailed(MAIN, 'nav-1', 'NS_BINDING_ABORTED');
  assert.equal('httpsFirstFallbackNavigationId' in aborted(events)[0], false);
});

test('the parent listens on the topic the engine tells it on, on the HTTPS-First branch only, and the event declares the field', () => {
  const header = read(TREE, 'docshell', 'base', 'StealthNavigationEvents.h');
  const listener = read(TREE, 'netwerk', 'ipc', 'DocumentLoadListener.cpp');
  const handler = read(ROOT, 'protocol', 'PageHandler.js');
  const topic = 'juggler-navigation-https-first-fallback';
  assert.ok(header.includes(`"${topic}"`), 'the engine tells the topic');
  assert.ok(handler.includes(`'${topic}'`), 'the parent listens on it');
  const branch = listener.match(/if \(isHTTPSFirstFixup\) \{([^}]*)\}/);
  assert.ok(branch, 'the HTTPS-First branch of the fixup');
  assert.match(branch[1], /StealthNotifyHttpsFirstFallback\(bc, mLoadIdentifier, loadState->GetLoadIdentifier\(\)\)/);
  assert.equal(listener.split('StealthNotifyHttpsFirstFallback(').length, 2, 'told from that branch alone');
  assert.match(read(ROOT, 'protocol', 'Protocol.js'), /httpsFirstFallbackNavigationId: t\.Optional\(t\.String\)/);
});
