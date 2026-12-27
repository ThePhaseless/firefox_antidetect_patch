// The navigation notifications of the docshell, heard by a real FrameTree.
//
// Their subject is nsDocLoader::GetAsSupports: a bare nsISupports. A wrapper of it has no `browsingContext` until
// something asks it for nsIDocShell, which happens or not by what else held the wrapper: about one navigation of a
// same-process frame in thirty found no frame, its document was committed with no navigation, and the client kept the
// frame's old address.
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
const plain = x => JSON.parse(JSON.stringify(x));

// toolkit/modules/EventEmitter.jsm: listeners get the event name first.
class EventEmitter {
  constructor() { this._l = new Map(); }
  on(name, fn) { if (!this._l.has(name)) this._l.set(name, new Set()); this._l.get(name).add(fn); }
  off(name, fn) { this._l.get(name)?.delete(fn); }
  once() {}
  emit(name, ...args) { for (const fn of [...(this._l.get(name) || [])]) fn(name, ...args); }
}

let uuids = 0;
const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({ generateUUID: () => ({ toString: () => `{generated-${++uuids}}` }) }) } },
  Ci: {},
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

const Ci = { nsIDocShell: {}, nsIWebProgress: { NOTIFY_STATE_DOCUMENT: 1, NOTIFY_LOCATION: 2 } };

function tree() {
  const observers = new Map();
  const scope = {
    Components: { interfaces: Ci, results: {}, utils: {} },
    Cc: new Proxy({}, { get: () => ({ getService: () => ({ addListener() {}, getWorkerDebuggerEnumerator: () => [] }) }) }),
    ChromeUtils: {
      generateQI: () => () => {},
      importESModule: () => ({
        Helper: class extends Helper {
          addObserver(handler, topic) { observers.set(topic, handler); return () => {}; }
          addProgressListener() { return () => {}; }
        },
        NetUtil: {}, setTimeout,
      }),
    },
    Runtime: class { constructor() { return { events: new Proxy({}, { get: () => () => () => {} }) }; } },
    dump: () => {},
  };
  const { FrameTree } = load('content/FrameTree.js', scope, ['FrameTree']);
  const frame = { _frameId: 'subframe-2', _pendingNavigationId: null, _children: new Set(), _browsingContext: { id: 2, parent: {} } };
  FrameTree.prototype._createFrame = function () {};
  FrameTree.prototype.frameForBrowsingContext = browsingContext => browsingContext?.id === 2 ? frame : null;
  const root = { group: {}, children: [], docShell: { QueryInterface: () => ({ getInterface: () => ({}) }) } };
  const frameTree = new FrameTree(root);
  const said = [];
  frameTree.emit = (event, ...args) => said.push([event, ...args]);
  // As XPConnect wraps it: the members of the interface are there once it has been asked for.
  const subject = {
    QueryInterface(iid) {
      assert.equal(iid, Ci.nsIDocShell);
      this.browsingContext = { id: 2 };
      return this;
    },
  };
  return { FrameTree, frame, said, observers, subject };
}

test('a navigation started on a docshell nobody asked for its interface yet reaches its frame', () => {
  const t = tree();
  t.observers.get('juggler-navigation-started-renderer')(t.subject, 'juggler-navigation-started-renderer', '77');
  assert.equal(t.frame._pendingNavigationId, 'nav-77');
  assert.deepEqual(t.said, [[t.FrameTree.Events.NavigationStarted, t.frame]]);
});

test('and its failure too', () => {
  const t = tree();
  let heard;
  t.FrameTree.prototype._onNavigationFailed = (subject, payload) => { heard = [subject.browsingContext?.id, payload]; };
  t.observers.get('juggler-navigation-failed-renderer')(t.subject, 'juggler-navigation-failed-renderer', '77 2152398861');
  assert.deepEqual(heard, [2, '77 2152398861']);
});
