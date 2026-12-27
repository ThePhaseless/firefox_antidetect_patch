// RULE: an input command reads the page when its event is BORN, never when the command arrives.
//
// The client sends a stroke at once, each command with its own instant (`stroke`, `at`). The gate of the page holds an
// early command until its instant. The keyup of an Enter that navigates is such a command: it arrives while the page is
// still the old one and is born after the navigation. The key used to take the window, the frame, the text input
// processor, the page id and the KeyboardEvent when it ARRIVED, before the gate, and hand them over after it: the
// processor of the dead window then throws "Could not convert JavaScript argument arg 0 [nsITextInputProcessor.keyup]".
// Now the page is read after the gate, in the task the key is handed over in.
//
// What this test does, from the tree and without a browser: it takes the real `_dispatchKeyEvent` out of PageAgent.js
// and runs it behind the real gate (StrokeBirth), on a frame tree whose document the test replaces (a navigation) while
// the keyup waits for its instant. The processor and the KeyboardEvent of a document that is gone throw, as the platform's
// do. The clock and the timer are the test's; it waits for the events the code promises (the answer of the command), never
// for a time.
//
// Red on the code as it was: the keyup answers with the error of the dead processor, and the live document hears nothing.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { settle } from './_turns.mjs';
import { StrokeBirth } from '../StrokeBirth.js';
import { Services, TASK_HELPER } from './_task.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'content/PageAgent.js'), 'utf8');
const handler = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8');

function bodyOf(code, header) {
  const at = code.indexOf(header);
  assert.ok(at >= 0, header + ' is in the source');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + header);
}

// The page of the test: `navigate()` replaces its document. What was made for a document that is gone throws when it is
// used, as the processor of a dead window does.
function page(code) {
  const clock = {t: 1000};
  const sleepers = [];
  const gate = new StrokeBirth({now: () => clock.t, sleep: () => new Promise(resolve => sleepers.push(resolve))});
  const world = {generation: 1, heard: [], pageIdsAsked: [], gate, clock};
  const dead = generation => generation !== world.generation;
  const frameOf = generation => {
    const tip = {
      setNextKeyBirth() { if (dead(generation)) throw new Error('Could not convert JavaScript argument arg 1 [nsITextInputProcessor.setNextKeyBirth]'); },
      keydown(event) { world.deliver('keydown', generation, event); },
      keyup(event) { world.deliver('keyup', generation, event); },
      commitCompositionWith() {},
    };
    class KeyboardEvent { constructor() { this.generation = generation; } }
    return {
      textInputProcessor: () => tip,
      domWindow: () => ({KeyboardEvent, browsingContext: {top: {id: 7}}}),
    };
  };
  world.deliver = (what, generation, event) => {
    if (dead(generation) || event.generation !== world.generation)
      throw new Error('Could not convert JavaScript argument arg 0 [nsITextInputProcessor.' + what + ']');
    world.heard.push({what, generation: world.generation});
  };
  const object = new Function('Services',
      'return {\n' + TASK_HELPER + ',\n' + bodyOf(code, 'async _dispatchKeyEvent(') + '\n};')(Services);
  object._frameTree = {mainFrame: () => frameOf(world.generation)};
  world.agent = object;
  // The gate is the parent's (PageHandler._passInputGate, then _keyBirth at the door of the window): a command reaches
  // the content once it has passed it.
  const parent = new Function('return {\n' + bodyOf(handler, 'async _passInputGate(') + ',\n' +
      bodyOf(handler, '_keyBirth(pageTarget, ticket, latency) {') + '\n};')();
  parent._inputGate = () => gate;
  const door = {_window: {windowUtils: {jugglerKeyBirth: at => at}}};
  world.navigate = () => { world.generation++; };
  world.advanceTo = async t => {
    clock.t = t;
    for (const wake of sleepers.splice(0))
      wake();
    await settle();
  };
  // The answer of a command: its error, or null.
  world.send = (type, at) => parent._passInputGate({stroke: 'enter', at, latency: 0})
      .then(ticket => object._dispatchKeyEvent({type, keyCode: 13, code: 'Enter', key: 'Enter', repeat: false, location: 0,
        born: parent._keyBirth(door, ticket, 0)}))
      .then(() => null, error => error.message);
  return world;
}

test('a keyup held at the gate beyond a navigation is heard by the document that is alive, with no error', async () => {
  const w = page(source);
  // The Enter: the keydown goes out at once (the first of the stroke), the keyup is planned 90 ms later and waits.
  const down = w.send('keydown', 0);
  const up = w.send('keyup', 90);
  assert.equal(await down, null, 'the keydown of the first document is delivered');
  await settle();
  assert.deepEqual(w.heard, [{what: 'keydown', generation: 1}], 'only the keydown has gone out; the keyup waits for its instant');
  // The keydown navigates: the document the keyup arrived for is gone before the keyup is born.
  w.navigate();
  await w.advanceTo(1090);
  const error = await up;
  assert.equal(error, null, 'the keyup answered with the error of the dead document: ' + error);
  assert.deepEqual(w.heard, [{what: 'keydown', generation: 1}, {what: 'keyup', generation: 2}],
      'the live document hears the keyup (heard: ' + JSON.stringify(w.heard) + ')');
});

test('a key that waits for nothing is made for the document it arrived at: the same read, in its task', async () => {
  const w = page(source);
  const down = w.send('keydown', 0);
  assert.equal(await down, null);
  assert.deepEqual(w.heard, [{what: 'keydown', generation: 1}], 'delivered at once, to the document it arrived at');
});
