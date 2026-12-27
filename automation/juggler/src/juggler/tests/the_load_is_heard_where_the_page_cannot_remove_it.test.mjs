// A page's `document.open()` removes every event listener of its window (Document::Open). Juggler told the client
// about a document's load from a listener it had added on that window, so the load of a document a page writes
// (`page.set_content`, or the page's own `document.open(); document.write(); document.close()`) was never told and
// `wait_for_load_state('load')` waited until the timeout. The load is an event of the frame actor, heard on the
// root of the window, where the page cannot remove it.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = file => fs.readFileSync(path.join(ROOT, file), 'utf8');

// The registration of the frame actor, as Juggler.js writes it.
function frameActorEvents() {
  const source = read('components/Juggler.js');
  const start = source.indexOf('{', source.indexOf('ActorManagerParent.addJSWindowActors('));
  let depth = 0;
  let end = start;
  do {
    if (source[end] === '{')
      depth++;
    else if (source[end] === '}')
      depth--;
    end++;
  } while (depth);
  return vm.runInNewContext(`(${source.slice(start, end)})`).JugglerFrame.child.events;
}

// JugglerFrameChild with agents that record what they are given, and a window whose listeners can be counted.
function frameActor() {
  const told = [];
  const listened = [];
  const agents = {
    channel: { bindToActor() {} },
    pageAgent: { onWindowEvent: event => told.push(event.type) },
    frameTree: { onWindowEvent() {} },
  };
  const scope = {
    Components: { interfaces: {} },
    dump: () => {},
    JSWindowActorChild: class {},
    ChromeUtils: {
      importESModule: url => url.endsWith('/Helper.js')
        ? {
          Helper: class {
            isFragmentRoot() { return true; }
            fragmentRootOf(browsingContext) { return browsingContext; }
            addEventListener(target, type) { listened.push(type); return () => {}; }
            removeListeners() {}
          },
        }
        : { initialize: () => agents },
    },
  };
  vm.createContext(scope);
  vm.runInContext(read('content/JugglerFrameChild.sys.mjs').replace(/^export /gm, '')
      + '\n;globalThis.__actor = new JugglerFrameChild();', scope);
  const actor = scope.__actor;
  const document = { documentURI: 'https://example.test/' };
  actor.browsingContext = { browserId: 1, id: 2, parent: null };
  actor.browsingContext.top = actor.browsingContext;
  actor.docShell = {};
  actor.contentWindow = {};
  actor.document = document;
  return { actor, document, told, listened };
}

test('the frame actor hears the load on the root of the window, in the capture phase', () => {
  const events = frameActorEvents();
  assert.equal(events.load?.capture, true);
  assert.equal(events.load.wantUntrusted, undefined, 'a `load` the page dispatches is not the document\'s load');
});

test('the actor puts no listener of its own on the window of the page', () => {
  const { actor, listened } = frameActor();
  actor.actorCreated();
  assert.deepEqual(listened, []);
});

test('the load of the document reaches the agent once, the load of anything else does not', () => {
  const { actor, document, told } = frameActor();
  actor.actorCreated();
  actor.handleEvent({ type: 'load', target: document });
  actor.handleEvent({ type: 'load', target: { localName: 'img' } });
  assert.deepEqual(told, ['load']);
});

test('nothing waits for a notification nobody sends', () => {
  assert.ok(!read('content/PageAgent.js').includes('juggler-document-open-loaded'));
});
