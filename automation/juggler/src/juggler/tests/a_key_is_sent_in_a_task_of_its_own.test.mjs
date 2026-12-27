// RULE: a key of ours is sent from a task of the event loop, with no script of ours below it.
//
// A key of a user reaches the page with no script on the stack, so Gecko drains the microtasks between one listener and
// the next, and a `preventDefault()` made in one of them stops the key. The key used to be handed to the text input
// processor from the handler of the command (a message of the actor, or the continuation of a promise), inside a level of
// microtasks: the first listener queued a microtask and the second one did not find it run.
//
// What this test does: the real `_dispatchKeyEvent`, `_insertText` and `_inATaskOfItsOwn` out of PageAgent.js, with a
// thread manager whose tasks the test runs itself. The microtasks of the page are the engine's and are read by the e2e of
// the wrapper; here the processor is called in a task, in the order of the commands, and the page is read in that task.
//
// Red on the code as it was: the processor is called before any task has run.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { StrokeBirth } from '../StrokeBirth.js';
import { settle } from './_turns.mjs';
import { TASK_HELPER } from './_task.mjs';

const source = fs.readFileSync(new URL('../content/PageAgent.js', import.meta.url), 'utf8');

function bodyOf(header) {
  const at = source.indexOf(header);
  assert.ok(at >= 0, header + ' is in PageAgent.js');
  const open = source.indexOf('{', source.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + header);
}

function page() {
  const tasks = [];
  const heard = [];
  const world = {generation: 1, tasks, heard, inTask: false};
  const hear = what => heard.push({what, inTask: world.inTask, generation: world.generation});
  const Services = {tm: {dispatchToMainThread: task => tasks.push(task)}};
  const object = new Function('Services', 'return {\n' + [
    TASK_HELPER, bodyOf('async _dispatchKeyEvent('), bodyOf('async _insertText('),
  ].join(',\n') + '\n};')(Services);
  class KeyboardEvent {}
  object._frameTree = {mainFrame: () => ({
    textInputProcessor: () => ({
      setNextKeyBirth() {},
      keydown: () => hear('keydown'),
      keyup: () => hear('keyup'),
      commitCompositionWith: text => hear('text:' + text),
    }),
    domWindow: () => ({KeyboardEvent, browsingContext: {top: {id: 7}}}),
  })};
  const gate = new StrokeBirth({now: () => 0, sleep: () => new Promise(() => {})});
  object._inputGate = () => gate;
  world.run = () => {
    for (const task of tasks.splice(0)) {
      world.inTask = true;
      try { task(); } finally { world.inTask = false; }
    }
  };
  world.key = type => object._dispatchKeyEvent({type, keyCode: 65, code: 'KeyA', key: 'a', repeat: false, location: 0});
  world.text = text => object._insertText({text});
  return world;
}

test('keydown, keyup and an inserted text reach the processor in a task, in the order of the commands', async () => {
  const w = page();
  let answered = 0;
  const sent = [w.key('keydown'), w.key('keyup'), w.text('é')].map(promise => promise.then(() => answered++));
  assert.deepEqual(w.heard, [], 'nothing is sent from the handler of the command');
  await settle();
  assert.equal(answered, 0, 'no command answers before its task has run');
  w.run();
  await Promise.all(sent);
  assert.deepEqual(w.heard.map(e => e.what), ['keydown', 'keyup', 'text:é']);
  assert.ok(w.heard.every(e => e.inTask));
});

test('the page is read in the task: a document replaced before it runs is not the one that hears the key', async () => {
  const w = page();
  const sent = w.key('keyup');
  w.generation = 2;
  w.run();
  await sent;
  assert.deepEqual(w.heard, [{what: 'keyup', inTask: true, generation: 2}]);
});

test('an error inside the task is the answer of the command', async () => {
  const w = page();
  const refused = assert.rejects(w.key('keypress'), /Unknown type keypress/);
  w.run();
  await refused;
});
