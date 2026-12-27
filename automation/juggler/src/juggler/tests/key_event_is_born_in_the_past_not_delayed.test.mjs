// A key with a latency is delivered at once and born that many ms in the past (B299); no timer of the content process.
//
// PageAgent._dispatchKeyEvent used to create the KeyboardEvent, wait `latency` ms on a setTimeout of the content
// process, then hand it to the text input processor. The wait moved the delivery itself: under load the page saw gaps
// and dwells of the timer, not of the declared timing. Now the key is delivered in the same turn, and the latency becomes the
// INSTANT of the birth: the parent process decides it (PageHandler._keyBirth, on the clock of ChromeUtils.now(), at
// the door of the window where the mouse's and the wheel's births are ordered) and the content declares what it got to
// the processor (nsITextInputProcessor.setNextKeyBirth, chrome only) just before the key; the processor stamps the key
// event with it: a pause between the two does not move it. Nothing is added to the web-exposed KeyboardEventInit, and
// no line of Mozilla's is rewritten: the logic lives in StealthInputEventBirth.h.
//
// The methods are the real ones, taken out of PageHandler.js and PageAgent.js, run against fakes of the window's door,
// the frame and the processor (the door gives back the instant it is asked for); the engine's side (IDL and C++) is
// checked on its source, as the engine is not built here.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { Services, TASK_HELPER, manualTasks } from './_task.mjs';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const TREE = path.join(JUGGLER, '..');
const read = rel => fs.readFileSync(path.join(JUGGLER, rel), 'utf8');
const readTree = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
// The code, not the comments that explain why it is gone.
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

function bodyOf(source, header) {
  const at = source.indexOf(header);
  assert.ok(at >= 0, header + ' is in the source');
  const open = source.indexOf('{', source.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + header);
}

// The gate of the page's input (juggler/StrokeBirth.js), on a clock that never moves (it reads NOW): no stroke is sent
// here.
const NOW = 1000;
const gateScope = {};
vm.createContext(gateScope);
vm.runInContext(read('StrokeBirth.js').replace(/^export /gm, '') + '\n;globalThis.__StrokeBirth = StrokeBirth;', gateScope);

const agentSource = read('content/PageAgent.js');
const methodSource = bodyOf(agentSource, 'async _dispatchKeyEvent(');
const methodCode = strip(methodSource);

// the real method, with the timers it could reach replaced by ones that record
function agent(services = Services) {
  const timers = [];
  const calls = [];
  const tip = {
    setNextKeyBirth: (...args) => calls.push(['setNextKeyBirth', ...args]),
    keydown: (...args) => calls.push(['keydown', ...args]),
    keyup: (...args) => calls.push(['keyup', ...args]),
    commitCompositionWith: (...args) => calls.push(['commitCompositionWith', ...args]),
  };
  class KeyboardEvent { constructor(type, init) { this.type = type; this.init = init; } }
  const frame = {textInputProcessor: () => tip, domWindow: () => ({KeyboardEvent, browsingContext: {top: {id: PAGE}}})};
  const make = new Function('setTimeout', 'Services', 'return {\n' + TASK_HELPER + ',\n' + methodSource + '\n};');
  const object = make((...args) => { timers.push(args); }, services);
  object._frameTree = {mainFrame: () => frame};
  return {object, timers, calls};
}

// The birth of a command with `latency`, as the parent decides it: the real PageHandler._keyBirth on a ticket of the
// real gate, the door of the window giving back the instant it is asked for.
const handlerSource = read('protocol/PageHandler.js');
const parent = new Function('return {\n' + bodyOf(handlerSource, '_keyBirth(pageTarget, ticket, latency) {') + '\n};')();
function born(latency) {
  const gate = new gateScope.__StrokeBirth({now: () => NOW, sleep: () => new Promise(() => {})});
  const door = {_window: {windowUtils: {jugglerKeyBirth: at => at}}};
  return parent._keyBirth(door, gate.enter({latency}), latency);
}

// the id of the top-level browsing context of the page, which the key is declared for
const PAGE = 7;
const base = {keyCode: 65, code: 'KeyA', key: 'a', repeat: false, location: 0};

test('no timer on the key path of _dispatchKeyEvent; it awaits an event of a stroke that is early, and the task it sends in', () => {
  assert.doesNotMatch(methodCode, /setTimeout|setInterval|requestAnimationFrame|new Promise/);
  const awaits = methodCode.match(/\bawait\b/g) || [];
  assert.equal(awaits.length, 1, 'the task of the key: the wait of a command that must wait is the parent\'s');
  assert.match(strip(bodyOf(handlerSource, 'async _passInputGate(')), /if \(ticket\.mustWait\(\)\)\s*await ticket\.due\(\);/);
  assert.match(methodCode, /await this\._inATaskOfItsOwn\(\(\) => \{/);
  assert.doesNotMatch(strip(TASK_HELPER), /setTimeout|setInterval|requestAnimationFrame|await/);
});

test('a keydown with a latency: declared, then delivered, in the same task', async () => {
  const q = manualTasks();
  const {object, timers, calls} = agent(q.Services);
  const sent = object._dispatchKeyEvent({...base, type: 'keydown', born: born(40)});
  assert.deepEqual(calls, [], 'nothing before the task');
  q.runOne();   // one task only: the three calls below are made in it
  // declared, delivered and taken back, and no timer was asked for
  assert.deepEqual(calls.map(c => c[0]), ['setNextKeyBirth', 'keydown', 'setNextKeyBirth']);
  assert.deepEqual(calls[2].slice(1), [0], 'taken back after the key');
  assert.deepEqual(calls[0].slice(1), [NOW - 40, PAGE], 'the instant the key is born at');
  assert.equal(calls[1].length, 3, 'keydown(event, flags): its own signature is untouched');
  assert.equal(timers.length, 0);
  assert.equal(q.tasks.length, 0, 'and no second task');
  await sent;
});

test('a keyup with a latency: declared, then delivered, in the same task', async () => {
  const q = manualTasks();
  const {object, timers, calls} = agent(q.Services);
  const sent = object._dispatchKeyEvent({...base, type: 'keyup', born: born(12.5)});
  assert.deepEqual(calls, [], 'nothing before the task');
  q.runOne();   // one task only: the three calls below are made in it
  assert.deepEqual(calls.map(c => c[0]), ['setNextKeyBirth', 'keyup', 'setNextKeyBirth']);
  assert.deepEqual(calls[2].slice(1), [0]);
  assert.deepEqual(calls[0].slice(1), [NOW - 12.5, PAGE]);
  assert.equal(calls[1].length, 3, 'keyup(event, flags)');
  assert.equal(timers.length, 0);
  assert.equal(q.tasks.length, 0, 'and no second task');
  await sent;
});

test('a keydown with text goes through commitCompositionWith, born in the past too', async () => {
  const q = manualTasks();
  const {object, timers, calls} = agent(q.Services);
  const sent = object._dispatchKeyEvent({...base, type: 'keydown', text: 'é', born: born(25)});
  assert.deepEqual(calls, [], 'nothing before the task');
  q.runOne();   // one task only: the three calls below are made in it
  assert.deepEqual(calls.map(c => c[0]), ['setNextKeyBirth', 'commitCompositionWith', 'setNextKeyBirth']);
  assert.deepEqual(calls[2].slice(1), [0]);
  assert.deepEqual(calls[0].slice(1), [NOW - 25, PAGE]);
  assert.equal(calls[1][1], 'é');
  assert.equal(calls[1].length, 3, 'commitCompositionWith(text, event)');
  assert.equal(timers.length, 0);
  assert.equal(q.tasks.length, 0, 'and no second task');
  await sent;
});

test('no latency (absent, 0, negative): 0 is declared, the key keeps its construction stamp', async () => {
  for (const latency of [undefined, 0, -3]) {
    const {object, calls} = agent();
    await object._dispatchKeyEvent({...base, type: 'keydown', born: born(latency)});
    assert.deepEqual(calls[0], ['setNextKeyBirth', 0, PAGE]);
    assert.equal(calls[1][0], 'keydown');
  }
});

test('the declared latency is taken back whatever happens: try/finally, setNextKeyBirth(0) last', async () => {
  assert.match(methodCode, /try \{[\s\S]*\} finally \{\s*tip\.setNextKeyBirth\(0\);\s*\}/);
  // a throw (keyup with text, unknown type) leaves the processor with no latency declared
  for (const event of [{type: 'keyup', text: 'x', born: born(30)}, {type: 'keypress', born: born(30)}]) {
    const {object, calls, timers} = agent();
    await assert.rejects(object._dispatchKeyEvent({...base, ...event}));
    assert.deepEqual(calls.at(-1), ['setNextKeyBirth', 0]);
    assert.equal(timers.length, 0);
  }
  // the processor throws at the key: the latency is still taken back, and the throw reaches the caller
  const {object, calls} = agent();
  const failing = {
    setNextKeyBirth: (...args) => calls.push(['setNextKeyBirth', ...args]),
    keydown: () => { throw new Error('boom'); },
  };
  object._frameTree = {mainFrame: () => ({textInputProcessor: () => failing, domWindow: () => ({KeyboardEvent: class {}, browsingContext: {top: {id: PAGE}}})})};
  await assert.rejects(object._dispatchKeyEvent({...base, type: 'keydown', born: born(30)}), /boom/);
  assert.deepEqual(calls, [['setNextKeyBirth', NOW - 30, PAGE], ['setNextKeyBirth', 0]]);
});

test('the only entries that deliver a key open the scope first of all, and nothing else of the processor opens one', () => {
  const code = strip(readTree('dom/base/TextInputProcessor.cpp'));
  const entries = ['TextInputProcessor::Keydown(Event* aDOMKeyEvent', 'TextInputProcessor::Keyup(Event* aDOMKeyEvent',
                   'TextInputProcessor::CommitCompositionWith(const nsAString& aCommitString'];
  for (const header of entries) {
    const body = bodyOf(code, header);
    // the first statement of the method: no early return and no assertion of Mozilla's runs before the scope takes the latency
    const open = body.indexOf('{', body.indexOf(')')) + 1;
    assert.ok(body.slice(open).trimStart().startsWith('StealthKeyBirthScope stealthBirth(mStealthKeyBirth);'),
              header + ': the scope is the first statement');
  }
  // one scope per entry, and no other function of the processor opens one (a second entry that delivers a key with no
  // scope, or with one in the wrong place, is a key born at its dispatch)
  assert.equal((code.match(/StealthKeyBirthScope\s+\w+\(/g) || []).length, entries.length);
  // the only stamps are those of the two functions that copy the key event to deliver it
  assert.equal((code.match(/StealthKeyBirthScope::Stamp\(/g) || []).length, 2);
  for (const header of ['nsresult TextInputProcessor::KeydownInternal(', 'nsresult TextInputProcessor::KeyupInternal(']) {
    assert.match(bodyOf(code, header), /StealthKeyBirthScope::Stamp\(keyEvent\);/, header + ' stamps');
  }
});

test('the latency stays the optional protocol field of the three key commands', () => {
  const protocol = read('protocol/Protocol.js');
  const fields = [...protocol.matchAll(/latency: t\.Optional\(t\.Number\)/g)];
  assert.ok(fields.length >= 3, 'dispatchKeyEvent, and the mouse and wheel commands, keep their latency');
  const at = protocol.indexOf('dispatchKeyEvent');
  assert.ok(at >= 0 && /latency: t\.Optional\(t\.Number\)/.test(protocol.slice(at, at + 700)),
            'dispatchKeyEvent declares latency as an optional number');
});

test('the interface gets one method; keydown, keyup and commitCompositionWith keep Mozilla\'s signatures', () => {
  const raw = readTree('dom/interfaces/base/nsITextInputProcessor.idl');
  assert.match(raw, /^ *void setNextKeyBirth\(in double aBirthTicks, \[optional\] in unsigned long long aPageId\);/m);
  const flat = strip(raw).replace(/\s+/g, ' ');
  assert.match(flat, /unsigned long keydown\(in Event aKeyboardEvent, \[optional\] in unsigned long aKeyFlags\);/);
  assert.match(flat, /boolean keyup\(in Event aKeyboardEvent, \[optional\] in unsigned long aKeyFlags\);/);
  assert.match(flat, /boolean commitCompositionWith\(in AString aCommitString, \[optional\] in Event aKeyboardEvent, \[optional\] in unsigned long aKeyFlags\);/);
  assert.doesNotMatch(flat, /aBirthTicks\);.*aBirthTicks\);/, 'one declaration of the birth, not one per method');
  // the birth is decided by one method of the window's utils, where the mouse's and the wheel's are
  assert.match(readTree('dom/interfaces/base/nsIDOMWindowUtils.idl'), /^ *double jugglerKeyBirth\(in double aBirthMs\);/m);
});

test('the processor stamps the copy of the key before it is dispatched, and setNextKeyBirth has one definition, in our file', () => {
  const cpp = readTree('dom/base/TextInputProcessor.cpp');
  const code = strip(cpp);
  for (const header of ['TextInputProcessor::Keydown(Event* aDOMKeyEvent', 'TextInputProcessor::Keyup(Event* aDOMKeyEvent',
                        'TextInputProcessor::CommitCompositionWith(const nsAString& aCommitString']) {
    const body = bodyOf(code, header);
    assert.ok(body.indexOf('StealthKeyBirthScope') < body.indexOf('Internal('), header + ': the scope is open before the key is delivered');
  }
  for (const [header, dispatch] of [['nsresult TextInputProcessor::KeydownInternal(', 'DispatchKeyboardEvent(eKeyDown'],
                                    ['nsresult TextInputProcessor::KeyupInternal(', 'DispatchKeyboardEvent(eKeyUp']]) {
    const body = bodyOf(code, header);
    const stamp = body.indexOf('StealthKeyBirthScope::Stamp(keyEvent);');
    assert.ok(stamp > 0, header + ' stamps its copy');
    assert.ok(stamp < body.indexOf(dispatch), header + ' stamps before the dispatch');
    assert.ok(stamp > body.indexOf('WidgetKeyboardEvent keyEvent(aKeyboardEvent);'), header + ' stamps the copy, never the event it was given');
  }
  // the only definition of the declaring method is in our file: it asserts the chrome caller and stores in the field
  assert.doesNotMatch(code, /TextInputProcessor::SetNextKeyBirth/);
  const own = strip(readTree('dom/base/StealthInputEventBirth.cpp'));
  assert.equal((own.match(/TextInputProcessor::SetNextKeyBirth\(/g) || []).length, 1);
  assert.match(own, /StealthSetNextKeyBirth\(mStealthKeyBirth, aBirthTicks, aPageId,\s*nsContentUtils::IsCallerChrome\(\)\)/);
  assert.doesNotMatch(code, /setTimeout|NS_NewTimer|NS_DelayedDispatch/);
});

test('the birth lives in our header: one use, an instant and no distance from now, nothing for a birth of 0', () => {
  const header = strip(readTree('dom/base/StealthInputEventBirth.h'));
  assert.match(header, /std::isfinite\(aBirthMs\) && aBirthMs != 0/);
  assert.doesNotMatch(header, /3600000/, 'a latency of seconds (or an hour) is a birth: no cap');
  assert.match(header, /aBirth.mBirthTicks = 0;/, 'the declared birth is used once');
  assert.match(header, /TimeStamp::ProcessCreation\(\) \+\s*TimeDuration::FromMilliseconds\(aBirthMs\)/, 'the instant, on the clock of ChromeUtils.now()');
  assert.match(header, /static void Stamp\(WidgetEventTime& aEvent\)/);
  assert.match(header, /MOZ_RELEASE_ASSERT\(aIsCallerChrome\)/);
});

test('the web-exposed KeyboardEventInit and KeyboardEvent get nothing', () => {
  for (const rel of ['dom/webidl/KeyboardEvent.webidl', 'dom/webidl/UIEvent.webidl']) {
    const webidl = strip(readTree(rel));
    assert.doesNotMatch(webidl, /latency|born|birth/i, rel + ' stays as upstream');
  }
});

test('the latency is declared for the page: the id of the top-level browsing context of the frame\'s window', async () => {
  assert.match(methodCode, /const pageId = frame\.domWindow\(\)\.browsingContext\.top\.id;/);
  // two pages of one process: each key is declared for its own page, the take-back declares no page
  for (const id of [7, 4294967297]) {
    const {object, calls} = agent();
    object._frameTree = {mainFrame: () => ({
      textInputProcessor: () => ({setNextKeyBirth: (...args) => calls.push(args), keydown: () => {}}),
      domWindow: () => ({KeyboardEvent: class {}, browsingContext: {id: 99, top: {id}}}),
    })};
    await object._dispatchKeyEvent({...base, type: 'keydown', born: born(30)});
    assert.deepEqual(calls, [[NOW - 30, id], [0]]);
  }
});

// insertText is a text the keys do not carry: its composition events are born as a key is.
function inserter(services = Services) {
  const {object, timers, calls} = agent(services);
  const insert = new Function('Services', 'return {\n' + bodyOf(agentSource, 'async _insertText(') + '\n};')(services);
  object._insertText = insert._insertText;
  return {object, timers, calls};
}

test('a text inserted with a latency: declared for the page, committed, taken back, in the same task', async () => {
  const q = manualTasks();
  const {object, timers, calls} = inserter(q.Services);
  const sent = object._insertText({text: 'жё', born: born(25)});
  assert.deepEqual(calls, [], 'nothing before the task');
  q.runOne();   // one task only
  assert.deepEqual(calls, [['setNextKeyBirth', NOW - 25, PAGE], ['commitCompositionWith', 'жё'], ['setNextKeyBirth', 0]]);
  assert.equal(timers.length, 0);
  assert.equal(q.tasks.length, 0, 'and no second task');
  await sent;
});

test('a text inserted with no latency declares 0', async () => {
  for (const latency of [undefined, 0, -3]) {
    const {object, calls} = inserter();
    await object._insertText({text: 'x', born: born(latency)});
    assert.deepEqual(calls[0], ['setNextKeyBirth', 0, PAGE]);
  }
});

test('the composition the processor commits for a text is born at the time of the scope', () => {
  const code = strip(readTree('dom/base/TextInputProcessor.cpp'));
  const body = bodyOf(code, 'nsresult TextInputProcessor::CommitCompositionInternal(');
  assert.match(body, /CommitComposition\(status, aCommitString, StealthKeyBirthScope::StealthEventTime\(\)\)/);
  assert.match(strip(readTree('dom/base/StealthInputEventBirth.h')), /static const WidgetEventTime\* StealthEventTime\(\)/);
});

test('insertText takes the latency and the stroke of a key command', () => {
  const protocol = read('protocol/Protocol.js');
  const at = protocol.indexOf("'insertText': {");
  const params = protocol.slice(at, protocol.indexOf('},', at));
  for (const field of ['latency', 'stroke', 'at'])
    assert.match(params, new RegExp(field + ': t\\.Optional\\('), field);
});
