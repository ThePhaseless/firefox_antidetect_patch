// RULE [F418]: the birth of a key and of an inserted text is decided in the parent process, where the mouse's and the
// wheel's are, once: at the door of the window of the page that gets it (nsIDOMWindowUtils.jugglerKeyBirth), right
// before the command is sent, after its root is known. The content process declares what it got and computes nothing:
// a birth decided in two processes has two orders, and a keydown after a click could be born before the click.
//
// The methods are the real ones, taken out of PageHandler.js and PageAgent.js, run against a door that records what it
// was asked; the order of the births of a window is the C++'s (TestStealthInputEventBirth.cpp).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { Services, TASK_HELPER } from './_task.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8').replace(/\r\n/g, '\n');
const handler = read('protocol/PageHandler.js');
const agent = read('content/PageAgent.js');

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

const NOW = 1000;
const scope = {};
vm.createContext(scope);
vm.runInContext(read('StrokeBirth.js').replace(/^export /gm, '') + '\n;globalThis.__StrokeBirth = StrokeBirth;', scope);

// A page of the parent: what it asks the door of its window and what it sends, in one log, in the order it happens.
function parent() {
  const log = [];
  let answers = 0;
  const door = name => ({windowUtils: {jugglerKeyBirth: at => {
    const ticks = 5000 + ++answers;
    log.push({step: 'birth', window: name, at, ticks});
    return ticks;
  }}});
  const methods = ["async ['Page.dispatchKeyEvent'](", '_keyBirth(', '_heldKey(', 'async _releaseBehind(',
    'async _passInputGate(', "async ['Page.insertText']("].map(head => methodText(handler, head)).join(',\n');
  const object = new Function('tracePageHandler', 'return {\n' + methods + '\n};')(() => {});
  const gate = new scope.__StrokeBirth({now: () => NOW, sleep: () => new Promise(() => {})});
  const send = async (root, namespace, method, event) => {
    log.push({step: 'send', root, method, type: event.type, behind: !!event.behind, born: event.born});
  };
  let front = null;
  Object.assign(object, {
    _isDragging: false,
    _keyRoots: new Map(),
    _inputGate: () => gate,
    _rootForInput: async () => { log.push({step: 'root'}); return 3; },
    _focusedRootId: () => 9,
    _contentChannel: {sendTo: send},
    _pageTarget: {
      _window: door('own'),
      activateAndRun: run => Promise.resolve(run(false, false)),
      pageInFrontAt: () => undefined,
      isInFront: () => !front,
      pageInFront: () => front,
    },
  });
  return {
    object, log,
    behind() { front = {_window: door('front'), channel: () => ({sendTo: send})}; },
    key: (type, extra) => object['Page.dispatchKeyEvent']({type, keyCode: 65, code: 'KeyA', key: 'a', repeat: false,
      location: 0, ...extra}),
  };
}

test('a key and a text: the root, then the birth at the door of the window, then the send with what the door answered', async () => {
  const p = parent();
  await p.key('keydown', {latency: 40});
  await p.key('keyup', {latency: 12});
  await p.object['Page.insertText']({text: 'é', latency: 25});
  assert.deepEqual(p.log.map(e => e.step), ['root', 'birth', 'send', 'root', 'birth', 'send', 'root', 'birth', 'send']);
  const births = p.log.filter(e => e.step === 'birth');
  assert.deepEqual(births.map(e => [e.window, e.at]), [['own', NOW - 40], ['own', NOW - 12], ['own', NOW - 25]]);
  assert.deepEqual(p.log.filter(e => e.step === 'send').map(e => e.born), births.map(e => e.ticks));
  // the door takes the place of the window in the order of births, the one the mouse and the wheel of the window take
  assert.match(fs.readFileSync(path.join(JUGGLER, '..', 'dom/base/StealthJugglerInput.h'), 'utf8'),
      /StealthKeyBirthAt\(\s*aBirthMs,\s*mozilla::StealthPageOfSource\(presShell\.get\(\), 0\)\)/);
});

test('with no latency and no stroke the door is asked for no birth (0)', async () => {
  const p = parent();
  await p.key('keydown', {});
  assert.equal(p.log.find(e => e.step === 'birth').at, 0);
});

test('a release behind a popup is born in the order of the window of the page that gets it', async () => {
  const p = parent();
  await p.key('keydown', {latency: 40});
  p.log.length = 0;
  p.behind();
  await p.key('keyup', {latency: 40});
  assert.deepEqual(p.log.map(e => e.step + (e.behind ? ':behind' : '') + (e.window ? ':' + e.window : '')),
      ['send:behind', 'birth:front', 'send']);
  assert.equal(p.log[0].born, undefined, 'the page of the keydown only lets the key go: no event, no birth');
  assert.equal(p.log[2].born, p.log[1].ticks);
});

test('the content declares the birth it is given and decides none', async () => {
  const calls = [];
  const tip = {setNextKeyBirth: (...args) => calls.push(args), keydown: () => {}, commitCompositionWith: () => {}};
  const frame = {textInputProcessor: () => tip,
    domWindow: () => ({KeyboardEvent: class {}, browsingContext: {top: {id: 7}}})};
  const object = new Function('Services', 'return {\n' + [TASK_HELPER, methodText(agent, 'async _dispatchKeyEvent('),
    methodText(agent, 'async _insertText(')].join(',\n') + '\n};')(Services);
  object._frameTree = {mainFrame: () => frame};
  await object._dispatchKeyEvent({type: 'keydown', keyCode: 65, code: 'KeyA', key: 'a', repeat: false, location: 0,
    born: 4242});
  await object._insertText({text: 'x', born: 4343});
  assert.deepEqual(calls, [[4242, 7], [0], [4343, 7], [0]]);
  assert.doesNotMatch(agent, /StrokeBirth|_inputGate/);
});
