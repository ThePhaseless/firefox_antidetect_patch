// RULE: a command that has just brought its page to the front sends its keys only when the document that holds the
// focus has it, asked process by process from the top; with the page already in front nothing is asked. The parent
// alone knows only the top of the window at "activate", and a key sent then reaches the <iframe> in the document of
// the top instead of the field of the frame of another process. The wait ends on an event: the answer, the process that
// goes away, the window no longer in front. The bound of the activation is only the net under it: the question is asked
// in the one activation chain of every window, and one that is never answered must not stop them all.
//
// The methods are the real ones, taken out of PageHandler.js and PageAgent.js.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const handler = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8');
const agent = fs.readFileSync(path.join(JUGGLER, 'content/PageAgent.js'), 'utf8');

function methodText(source, head) {
  const at = source.indexOf('\n  ' + head);
  assert.ok(at >= 0, head + ' is a method');
  let depth = 0;
  for (let i = source.indexOf('{', source.indexOf(') {\n', at)); i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + head);
}

const turns = async () => { for (let i = 0; i < 20; i++) await new Promise(setImmediate); };

// A page whose focus is in a frame two processes below its top: 1 -> 2 -> 3.
function page() {
  const listeners = new Map();
  const window = {
    addEventListener: (name, f) => listeners.set(name, f),
    removeEventListener: name => listeners.delete(name),
    // The door where the births are decided is another test's.
    windowUtils: {jugglerKeyBirth: at => at},
  };
  const browser = {browsingContext: {id: 1}};
  browser.ownerDocument = {activeElement: browser};
  const Services = {focus: {activeWindow: window}, tm: {dispatchToMainThread: f => setImmediate(f)}};
  const helper = {
    addEventListener: (target, name, f) => { target.addEventListener(name, f); return () => target.removeEventListener(name); },
    on: () => () => {},
    collectAllBrowsingContexts: () => [{id: 2}, {id: 3}],
  };
  const methods = ['async _rootForInput(', 'async _settledFocusRoot(', '_keyBirth(', "async ['Page.insertText']("]
      .map(head => methodText(handler, head)).join(',\n');
  const timers = [], dumped = [];
  const object = new Function('Services', 'helper', 'PageTarget', 'setTimeout', 'clearTimeout', 'dump', 'return {\n' + methods + '\n};')(
      Services, helper, {Events: {DialogOpened: 'dialog'}, ACTIVATION_WAIT_MS: 5000},
      (f, ms) => { const timer = {f, ms, cleared: false}; timers.push(timer); return timer; },
      timer => { timer.cleared = true; }, text => dumped.push(text));
  // one command at a time, for every window, as TargetRegistry's activation chain
  let chain = Promise.resolve();
  const asked = [], typed = [], answers = [];
  let cameForward = true;
  object._pageTarget = {
    _window: window,
    linkedBrowser: () => browser,
    dialogs: () => [],
    activateAndRun: run => (chain = chain.then(() => run(true, cameForward))),
  };
  object._passInputGate = async () => ({born: () => null, birthToDeclare: () => 0});
  object._focusedRootId = () => 'what the parent sees';
  object._contentChannel = {
    mainRootId: () => 1,
    frameRootOf: context => context.id,
    sendTo(root, namespace, method, params) {
      if (method !== 'focusHere') {
        typed.push({root, method});
        return Promise.resolve();
      }
      asked.push(root);
      return new Promise((resolve, reject) => answers.push({resolve, reject}));
    },
  };
  return {object, Services, listeners, asked, typed, answers, timers, dumped, inFront: () => { cameForward = false; }};
}

test('a page brought forward types in the process that holds the focus, once that document has it', async () => {
  const p = page();
  const done = p.object['Page.insertText']({text: 'a'});
  await turns();
  p.answers[0].resolve({remote: 2});
  await turns();
  p.answers[1].resolve({remote: 3});
  await turns();
  assert.deepEqual(p.asked, [1, 2, 3]);
  assert.deepEqual(p.typed, [], 'nothing is typed before the last document has the focus');
  p.answers[2].resolve({});
  await done;
  assert.deepEqual(p.typed, [{root: 3, method: 'insertText'}]);
  assert.equal(p.listeners.size, 0);
});

test('a page already in front is not asked', async () => {
  const p = page();
  p.inFront();
  await p.object['Page.insertText']({text: 'a'});
  assert.deepEqual(p.asked, []);
  assert.deepEqual(p.typed, [{root: 'what the parent sees', method: 'insertText'}]);
});

for (const [name, end] of [
  ['the process of the frame goes away', p => p.answers[1].reject(new Error('gone'))],
  ['its document is left', p => p.answers[1].resolve({lost: true})],
  ['the window is no longer in front', p => p.listeners.get('deactivate')()],
]) {
  test('the wait ends when ' + name, async () => {
    const p = page();
    const done = p.object['Page.insertText']({text: 'a'});
    await turns();
    p.answers[0].resolve({remote: 2});
    await turns();
    end(p);
    await done;
    assert.deepEqual(p.typed, [{root: 'what the parent sees', method: 'insertText'}]);
    assert.equal(p.listeners.size, 0);
  });
}

test('a question that is never answered does not hold the key, nor the command after it', async () => {
  const p = page();
  const first = p.object['Page.insertText']({text: 'a'});
  const second = p.object['Page.insertText']({text: 'b'});
  await turns();
  // the frame dies and the channel keeps the request for an actor that never comes
  p.answers[0].resolve({remote: 2});
  await turns();
  assert.deepEqual(p.typed, []);
  assert.equal(p.timers[0].ms, 5000);
  p.inFront();
  p.timers[0].f();
  await Promise.all([first, second]);
  assert.deepEqual(p.typed, [{root: 'what the parent sees', method: 'insertText'}, {root: 'what the parent sees', method: 'insertText'}]);
  assert.equal(p.dumped.length, 1);
  assert.equal(p.listeners.size, 0);
});

test('an answer in time stops the net', async () => {
  const p = page();
  const done = p.object['Page.insertText']({text: 'a'});
  await turns();
  p.answers[0].resolve({});
  await done;
  assert.equal(p.timers[0].cleared, true);
  assert.deepEqual(p.dumped, []);
});

test('the bound is the one of the activation', () => {
  const registry = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8');
  assert.match(registry, /PageTarget\.ACTIVATION_WAIT_MS = ACTIVATION_WAIT_MS;/);
});

test('the content answers with the remote frame, or when its document has the focus', async () => {
  const listeners = new Map();
  let focused = false;
  const view = {
    addEventListener: (name, f) => listeners.set(name, f),
    removeEventListener: name => listeners.delete(name),
  };
  const document = {activeElement: null, defaultView: view, hasFocus: () => focused};
  const object = new Function('return {\n' + methodText(agent, 'async _focusHere(') + '\n};')();
  object._frameTree = {mainFrame: () => ({domWindow: () => ({document})})};

  document.activeElement = {browsingContext: {id: 2}, contentDocument: null};
  assert.deepEqual(await object._focusHere(), {remote: 2});

  document.activeElement = null;
  let answer;
  object._focusHere().then(a => { answer = a; });
  await turns();
  assert.equal(answer, undefined, 'no answer before the focus');
  focused = true;
  listeners.get('focus')({type: 'focus'});
  await turns();
  assert.deepEqual(answer, {});
  assert.equal(listeners.size, 0);
});
