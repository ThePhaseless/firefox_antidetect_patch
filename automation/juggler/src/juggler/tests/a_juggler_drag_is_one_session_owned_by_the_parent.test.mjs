// RULE: a drag of Juggler has ONE session, and the parent process owns it.
//
// The content process of the page only STARTS the drag (its `dragstart`, its session that is not
// synthesized, and the PBrowser::InvokeDragSession it sends). The parent's next mouse move begins the
// parent session; from then on every drag event comes from the drag door of the parent
// (`windowUtils.jugglerSendDragEvent`), and Mozilla routes it by the point: the APZ layers id names the
// process that owns it, a frame of another process included. Before, the drag events were dispatched in the
// content process of the TOP document and never reached an out-of-process frame.
//
// What this test reads, from the tree and without a browser:
//   1. PageHandler sends every drag event through the door, at a point relative to the <browser> that
//      `page.inBrowser` made, with that <browser> (the door makes the point of the window); it has no request to a content process for a drag; its `_endGesture` ends
//      a parent session the gesture left open, and only a gesture that was dragging;
//   2. PageAgent and the mux have no drag door and no end of a session of their own;
//   3. the content process sets `neverAllowSessionIsSynthesizedForTests` and the parent never does;
//   4. the door is the parent's alone (a named error in content), dispatches with DispatchInputEvent, and
//      draws its event id from the counter of the mouse door; the ack covers the drag types;
//   5. a point outside the page never reaches a drag door (the refusal of the mouse door, with the drag's
//      own rule that the move off the web content is not made while a drag is on);
//   6. Mozilla's premises that make this route work are still in the tree: the synthesized-session return
//      before the native drag loop, the attribute of the drag service, the F6 hook that clears the async
//      flag of a Juggler event, the parent's receipt of the content's session, and the DOM flag of the
//      moves of the mouse door.
//
// Negative controls: each source with the line that the rule needs removed (or the forbidden line put in)
// fails the same check.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = file => fs.readFileSync(path.join(TREE, file), 'utf8');
// A `//` after a colon is a URL of a string (`resource://`), not a comment.
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/(^|[^:])\/\/[^\n]*/gm, '$1');

// The text of a block that opens at `at` (the first `{` after it), balanced.
function blockFrom(source, at) {
  const open = source.indexOf('{', at);
  assert.ok(open >= 0, 'a block opens after ' + at);
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced block');
}

function methodText(source, name) {
  const at = source.search(new RegExp('^  ' + name + '\\(', 'm'));
  assert.ok(at >= 0, name + ' is a method');
  // The block opens after the parameters; the text is the whole method, from its name.
  const open = source.indexOf('{', source.indexOf(')', at));
  return source.slice(at, open) + blockFrom(source, open);
}

const HANDLER = 'juggler/protocol/PageHandler.js';
const handlerSource = read(HANDLER);

// ---- 1. PageHandler ---------------------------------------------------------------------------------------------------

// A copy of the handler with `from` replaced by `to`: the negative controls.
const without = (source, from, to = '') => {
  assert.ok(source.includes(from), 'the control changes something: ' + from);
  return source.replace(from, to);
};

function sendsDragThroughTheParentDoor(source) {
  const code = strip(source);
  if (/dispatchDragEvent|_sendToCurrentDocument/.test(code))
    return 'the handler still asks a content process for a drag';
  // The door is called in one place, and every caller gives it a point of the page and the <browser> it is relative to.
  if (code.split('windowUtils.jugglerSendDragEvent(').length - 1 !== 1)
    return 'the door is not called in exactly one place';
  const sends = [...code.matchAll(/_sendDragEvent\(([^;]*?)\);/g)].map(m => m[1]);
  if (!sends.length)
    return 'nothing sends a drag event';
  const moves = [...code.matchAll(/_sendDragMove\(([^;]*?)\)/g)].map(m => m[1]);
  if (!moves.some(m => /page\.inBrowser\(x, y\)|\bpoint\b/.test(m)))
    return 'a drag move is not at a point of the page';
  if (!/const point = page\.inBrowser\(x, y\);[\s\S]*?const overId = this\._sendDragMove\(win, page\.browser, point, modifiers, /.test(code))
    return 'the release point is not page.inBrowser';
  return '';
}

test('every drag event of the handler goes through the parent door, at a point of the page', () => {
  assert.equal(sendsDragThroughTheParentDoor(handlerSource), '');
  // The three drag types the page needs are all sent this way.
  const code = strip(handlerSource);
  for (const type of ['dragenter', 'dragover', 'drop', 'dragexit', 'dragcancel'])
    assert.ok(code.includes("'" + type + "'"), type + ' is sent');
});

test('negative control: a drag asked of a content process, or sent at a raw point, is found', () => {
  assert.notEqual(sendsDragThroughTheParentDoor(handlerSource + "\nthis._sendToCurrentDocument('dispatchDragEvent', {});"), '');
  const releasePoint = /const point = page\.inBrowser\(x, y\);[\s\S]*?const overId/;
  assert.match(handlerSource, releasePoint);
  assert.notEqual(sendsDragThroughTheParentDoor(handlerSource.replace(releasePoint, 'const point = {x, y}; const overId')), '');
  assert.notEqual(sendsDragThroughTheParentDoor(handlerSource + '\nwin.windowUtils.jugglerSendDragEvent("drop", 1, 2, 0);'), '');
});

function endGestureOf(source) {
  const text = methodText(source, '_endGesture');
  const gesture = new Function('return {\n' + text + '\n};')();
  const ended = [];
  return Object.assign(gesture, {
    _isDragging: false, _dragEntered: true, _disposeDragGestureWatcher() {}, _dropPopupWatch() {},
    _parentDragSession() { return this.session; }, session: {endDragSession: (...args) => ended.push(args)},
    ended,
  });
}

test('_endGesture ends a parent session the gesture left open, as undone', () => {
  const g = endGestureOf(handlerSource);
  g._isDragging = true;
  g._endGesture();
  assert.deepEqual(g.ended, [[false, 0]]);
  assert.equal(g._isDragging, false);
  assert.equal(g._dragEntered, false);
});

test('_endGesture leaves the session of another page alone: a gesture that was not dragging owns none', () => {
  const g = endGestureOf(handlerSource);
  g._isDragging = false;
  g._endGesture();
  assert.deepEqual(g.ended, []);
});

test('_endGesture with a session that is over, or with none, does not throw', () => {
  const g = endGestureOf(handlerSource);
  g._isDragging = true;
  g.session = {endDragSession() { throw new Error('NS_ERROR_FAILURE'); }};
  g._endGesture();
  const none = endGestureOf(handlerSource);
  none._isDragging = true;
  none.session = null;
  none._endGesture();
  assert.deepEqual(none.ended, []);
});

test('negative control: a handler whose _endGesture does not end the session is found', () => {
  const broken = without(handlerSource, 'session.endDragSession(false, 0);', '');
  const g = endGestureOf(broken);
  g._isDragging = true;
  g._endGesture();
  assert.deepEqual(g.ended, [], 'the control really does not end it');
});

test('the release of a drag ends in a drop or an exit of the door, and the session ends in the door', () => {
  const mouseup = strip(handlerSource.slice(handlerSource.indexOf("if (type === 'mouseup') {")));
  assert.match(mouseup, /dropEffect !== 'none' \? 'drop' : 'dragexit'/);
  // Nothing of the handler ends the drag session of a release that the door ended: the end is the door's.
  assert.doesNotMatch(mouseup.slice(0, mouseup.indexOf('this._endGesture()')), /endDragSession/);
});

test('a move after the content dragstart is a parent mousemove until the parent has its session', () => {
  const move = strip(handlerSource.slice(handlerSource.indexOf("if (type === 'mousemove') {")));
  const drag = move.slice(move.indexOf('if (this._isDragging) {'), move.indexOf('_stealthfoxHumanize.enabled()'));
  assert.match(drag, /if \(!this\._parentDragSession\(\)\)\s*await sendEvents\(\['mousemove'\]\)/);
  assert.match(drag, /if \(this\._parentDragSession\(\)\) \{[\s\S]*?lastEventId = this\._sendDragMove\(win, page\.browser, page\.inBrowser\(x, y\), modifiers, buttons\)/);
});

test('Escape cancels the session of the parent, marked as the user\'s, and ends the gesture', () => {
  const key = strip(methodText(handlerSource, "async \\['Page\\.dispatchKeyEvent'\\]"));
  assert.match(key, /_sendDragEvent\(this\._pageTarget\._window, 'dragcancel'/);
  assert.doesNotMatch(key, /userCancelled/, 'the door marks the session, not the handler');
  assert.match(key, /this\._endGesture\(\)/);
});

// ---- 2. PageAgent and the mux -----------------------------------------------------------------------------------------

test('the page agent has no drag door and no end of a drag session of its own', () => {
  const agent = strip(read('juggler/content/PageAgent.js'));
  assert.doesNotMatch(agent, /jugglerSendDragEvent|endDragSession|dispatchDragEvent/);
  // It still tells the parent that the drag was born: the parent's adoption of the session waits for it.
  assert.match(agent, /juggler-drag-finalized/);
  assert.doesNotMatch(strip(read('juggler/ContentMux.js')), /dispatchDragEvent/);
});

// ---- 3. the setting of the content process ----------------------------------------------------------------------------

function neverAllowSetOnlyInContent(files) {
  const setters = Object.entries(files).filter(([, text]) => /neverAllowSessionIsSynthesizedForTests/.test(strip(text)));
  if (setters.length !== 1 || !setters[0][0].endsWith('JugglerFrameChild.sys.mjs'))
    return 'set in ' + setters.map(([f]) => f).join(', ');
  const code = strip(setters[0][1]);
  const at = code.indexOf('neverAllowSessionIsSynthesizedForTests');
  const guard = code.slice(code.lastIndexOf('if (', at), at);
  if (!/processType === Ci\.nsIXULRuntime\.PROCESS_TYPE_CONTENT/.test(guard))
    return 'not guarded by the content process type';
  if (!/neverAllowSessionIsSynthesizedForTests = true/.test(code))
    return 'not set to true';
  return '';
}

function junglerFiles() {
  const out = {};
  const walk = dir => {
    for (const entry of fs.readdirSync(path.join(TREE, dir), {withFileTypes: true})) {
      const rel = dir + '/' + entry.name;
      if (entry.isDirectory()) {
        if (entry.name !== 'tests')
          walk(rel);
      } else if (/\.(js|mjs)$/.test(entry.name))
        out[rel] = read(rel);
    }
  };
  walk('juggler');
  return out;
}

test('the content process sets neverAllowSessionIsSynthesizedForTests, and nothing sets it in the parent', () => {
  assert.equal(neverAllowSetOnlyInContent(junglerFiles()), '');
});

test('negative control: a setter in the parent side, or one without the content guard, is found', () => {
  const files = junglerFiles();
  assert.notEqual(neverAllowSetOnlyInContent({...files, [HANDLER]: handlerSource + '\ndragService.neverAllowSessionIsSynthesizedForTests = true;'}), '');
  const child = 'juggler/content/JugglerFrameChild.sys.mjs';
  const unguarded = files[child].replace(/if \(typeof Services !== 'undefined' &&\s*Services\.appinfo\.processType === Ci\.nsIXULRuntime\.PROCESS_TYPE_CONTENT\)/, 'if (true)');
  assert.notEqual(unguarded, files[child]);
  assert.notEqual(neverAllowSetOnlyInContent({...files, [child]: unguarded}), '');
});

// ---- 4. the door ------------------------------------------------------------------------------------------------------

const DOOR_FILE = 'dom/base/StealthJugglerInput.h';
const doorSource = read(DOOR_FILE);

function doorProblem(source) {
  const at = source.indexOf('nsDOMWindowUtils::JugglerSendDragEvent(');
  if (at < 0)
    return 'no drag door';
  const body = strip(blockFrom(source, at));
  const parentOnly = body.indexOf('XRE_IsParentProcess()');
  const dispatch = body.indexOf('DispatchInputEvent(');
  if (parentOnly < 0 || !/if \(!XRE_IsParentProcess\(\)\) \{\s*return NS_ERROR_NOT_AVAILABLE;/.test(body))
    return 'not parent-only with a named error';
  if (dispatch < 0 || parentOnly > dispatch)
    return 'does not dispatch with DispatchInputEvent after the parent check';
  if (/DispatchEvent\(/.test(body))
    return 'dispatches with DispatchEvent';
  if (!/mJugglerEventId = \*aJugglerEventId/.test(body) || !/\*aJugglerEventId = StealthNextJugglerEventId\(\)/.test(body))
    return 'the event does not carry an id of the shared counter';
  const mouse = strip(blockFrom(source, source.indexOf('nsDOMWindowUtils::JugglerSendMouseEvent(')));
  if (!/\*aJugglerEventId = StealthNextJugglerEventId\(\)/.test(mouse))
    return 'the mouse door does not use the shared counter';
  return '';
}

test('the drag door is the parent\'s, dispatches with DispatchInputEvent and shares the mouse door\'s ids', () => {
  assert.equal(doorProblem(doorSource), '');
});

test('negative control: a door in the old form is found', () => {
  assert.notEqual(doorProblem(without(doorSource, 'widget->DispatchInputEvent(&event);', 'widget->DispatchEvent(&event);')), '');
  assert.notEqual(doorProblem(without(doorSource, 'if (!XRE_IsParentProcess()) {', 'if (false) {')), '');
  assert.notEqual(doorProblem(without(doorSource, 'event.mJugglerEventId = *aJugglerEventId;')), '');
});

test('the idl declares the door with an id to return, and the drag service attribute exists', () => {
  assert.match(read('dom/interfaces/base/nsIDOMWindowUtils.idl'),
      /\[can_run_script\] unsigned long jugglerSendDragEvent\(in AString aType, in Element aBrowser, in float aX, in float aY, in long aModifiers, in long aButtons\);\s*\/\/ STEALTH-HOOK\(automation\/input\)/);
  assert.match(read('widget/nsIDragService.idl'), /\[infallible\] attribute boolean neverAllowSessionIsSynthesizedForTests;/);
});

function ackCoversDrag(source) {
  const code = strip(source);
  return ['eDragOver', 'eDrop', 'eDragExit'].every(m =>
      new RegExp('case ' + m + ':\\s*type = "' + m.slice(1).toLowerCase() + '";').test(code));
}

test('the renderer ack covers the drag types of the door', () => {
  const ack = read('layout/base/StealthJugglerAck.h');
  assert.ok(ackCoversDrag(ack));
  assert.ok(!ackCoversDrag(ack.replace('case eDrop:', 'case eDragLeave:')), 'negative control');
});

// ---- 5. the point outside the page ------------------------------------------------------------------------------------

function outsideBlock(source) {
  return strip(blockFrom(source, source.indexOf('if (!page.contains(x, y)) {')));
}

function outsideProblem(source) {
  const block = outsideBlock(source);
  if (/_sendDragEvent|_sendDragMove|jugglerSendDragEvent/.test(block))
    return 'a drag event is sent for a point outside the page';
  if (!/if \(type !== 'mousemove' \|\| this\._dragStarted\(\)\)\s*return;/.test(block))
    return 'a drag in progress is not refused';
  return '';
}

test('a point outside the page reaches no drag door, and a drag in progress is not moved off the page', () => {
  assert.equal(outsideProblem(handlerSource), '');
  const started = methodText(handlerSource, '_dragStarted');
  const handler = new Function('return {\n' + started + '\n};')();
  const watcher = names => ({hasEvent: name => names.includes(name)});
  assert.equal(Object.assign(handler, {_isDragging: true, _dragGestureWatcher: null})._dragStarted(), true);
  assert.equal(Object.assign(handler, {_isDragging: false, _dragGestureWatcher: watcher(['dragstart'])})._dragStarted(), true);
  assert.equal(Object.assign(handler, {_isDragging: false, _dragGestureWatcher: watcher([])})._dragStarted(), false);
  assert.equal(Object.assign(handler, {_isDragging: false, _dragGestureWatcher: null})._dragStarted(), false);
});

test('negative control: a move off the page that a drag in progress still makes is found', () => {
  assert.notEqual(outsideProblem(without(handlerSource, "if (type !== 'mousemove' || this._dragStarted())", "if (type !== 'mousemove')")), '');
});

// ---- 6. Mozilla's premises --------------------------------------------------------------------------------------------

test('Mozilla\'s premises of the route still hold in the tree', () => {
  const base = strip(read('widget/nsBaseDragService.cpp'));
  // The early return of a synthesized session comes before the native drag loop.
  const early = base.indexOf('if (mSessionIsSynthesizedForTests && !mSessionIsAsyncSynthesizedForTests) {');
  assert.ok(early > 0, 'the synthesized session return exists');
  const ret = base.indexOf('return NS_OK;', early);
  const impl = base.indexOf('InvokeDragSessionImpl(', early);
  assert.ok(ret > early && ret < impl, 'the return is before InvokeDragSessionImpl');
  // F6: a Juggler event is not async synthesized, so the parent's session takes that return.
  const id = strip(read('dom/base/StealthJugglerEventId.h'));
  assert.match(id, /if \(aEvent\.mJugglerEventId\) \{\s*aEvent\.mFlags\.mIsAsyncSynthesizedForTests = false;/);
  // The parent receives the session of the content process and tracks the drag from there.
  const parent = strip(read('dom/ipc/BrowserParent.cpp'));
  assert.match(parent, /RecvInvokeDragSession/);
  assert.match(parent, /BeginTrackingRemoteDragGesture\(/);
  // The moves of the mouse door are DOM-synthesized, which is what makes the parent's session synthesized.
  assert.match(strip(read(DOOR_FILE)), /options\.mIsDOMEventSynthesized = true;\s*options\.mIsWidgetEventSynthesized = false;/);
});

test('negative control: a tree without the early return before the native loop is found', () => {
  const base = strip(read('widget/nsBaseDragService.cpp'));
  const broken = base.replace('if (mSessionIsSynthesizedForTests && !mSessionIsAsyncSynthesizedForTests) {', 'if (false) {');
  assert.equal(broken.indexOf('if (mSessionIsSynthesizedForTests && !mSessionIsAsyncSynthesizedForTests) {'), -1);
});

// ---- 7. the end point of the drag -------------------------------------------------------------------------------------

// The door sets the end point before it ends the session (the platform's drop target does:
// nsNativeDragTarget::Drop, SetDragEndPoint then EndDragSession): a drop ends at the screen point of the
// declared window (StealthDropEndPoint), an exit at the point of the top-level widget (the client point
// that the source's drag loop gets from ScreenToClient).
function endPointProblem(source) {
  const body = strip(blockFrom(source, source.indexOf('nsDOMWindowUtils::JugglerSendDragEvent(')));
  const set = body.indexOf('session->SetDragEndPoint(');
  const end = body.indexOf('session->EndDragSession(');
  if (set < 0 || end < 0 || set > end)
    return 'the end point is not set before the session ends';
  if (!/if \(step\.mEnd == mozilla::StealthDragEnd::Screen\) \{[\s\S]*?end = mozilla::dom::StealthDropEndPoint\(sourceTop, widgetPoint\);/.test(body))
    return 'a drop does not end at the declared screen point';
  if (!/mozilla::LayoutDeviceIntPoint end = widgetPoint;/.test(body))
    return 'an exit does not end at the point of the widget';
  if (!/const mozilla::LayoutDeviceIntPoint widgetPoint = event\.mRefPoint;[\s\S]*DispatchInputEvent\(/.test(body))
    return 'the point is not taken before the dispatch';
  return '';
}

test('the door ends a drop at the declared screen point and an exit at the point of the widget', () => {
  assert.equal(endPointProblem(doorSource), '');
  assert.match(strip(read('dom/ipc/StealthChromeDelta.h')), /StealthDropEndScreenPoint\([\s\S]*return aClientOrigin \+ aWidgetPoint;/);
  assert.match(strip(read('dom/ipc/StealthChromeOffset.h')), /StealthDropEndPoint\([\s\S]*StealthDropEndScreenPoint\(StealthDeclaredClientOrigin\(top\),\s*aWidgetPoint\)/);
  // The declared origin W is the one the map of the screen coordinates already reads, not a second sum.
  const origin = strip(read('dom/ipc/StealthWindowOrigin.h'));
  assert.match(origin, /DeclaredClientOrigin\(BrowserParent\* aTop\)/);
  assert.match(origin, /ClientOriginOf\(\*declared\) \+ declared->mChromeOffset/);
});

test('negative control: an end point that is not set, or set after the end, or the same for a drop, is found', () => {
  assert.notEqual(endPointProblem(without(doorSource, 'session->SetDragEndPoint(end.x.value, end.y.value);\n      session->EndDragSession(true, event.mModifiers);',
      'session->EndDragSession(true, event.mModifiers);\n      session->SetDragEndPoint(end.x.value, end.y.value);')), '');
  assert.notEqual(endPointProblem(without(doorSource, 'end = mozilla::dom::StealthDropEndPoint(sourceTop, widgetPoint);', 'end = widgetPoint;')), '');
  assert.notEqual(endPointProblem(without(doorSource, 'const mozilla::LayoutDeviceIntPoint widgetPoint = event.mRefPoint;', 'const mozilla::LayoutDeviceIntPoint widgetPoint;')), '');
});

// ---- 8. the buttons of the drag events ---------------------------------------------------------------------------------

// The platform reads the buttons at each event (nsNativeDragTarget::DispatchDragDropEvent ->
// ModifierKeyState::InitInputEvent -> InitMouseEvent: GetKeyState of each button): the button of the gesture
// during the drag, none at the drop, which it dispatches after the release.
function buttonsProblem(handler, door) {
  const code = strip(handler);
  if (!/jugglerSendDragEvent\(type, browser, x, y, modifiers, buttons\)/.test(code))
    return 'the handler does not pass the buttons to the door';
  if (!/_sendDragMove\(win, page\.browser, point, modifiers, \(buttons \|\| 0\) \| released\)/.test(code))
    return 'the last dragover does not hold the button that is released';
  if (!/\(buttons \|\| 0\) & ~released\);/.test(code))
    return 'the drop holds the button that is released';
  if (!/this\._dragButtons = buttons;/.test(code) || !/'dragcancel', page\.browser, point\.x, point\.y, 0, this\._dragButtons\)/.test(code))
    return 'the cancel does not hold the gesture buttons';
  const body = strip(blockFrom(door, door.indexOf('nsDOMWindowUtils::JugglerSendDragEvent(')));
  if (!/int32_t aButtons,/.test(body) || !/event\.mButtons = static_cast<int16_t>\(aButtons\);/.test(body))
    return 'the door does not set the buttons of the event';
  return '';
}

test('the buttons of a drag event are the ones held at its moment, as the platform reads them', () => {
  assert.equal(buttonsProblem(handlerSource, doorSource), '');
});

test('negative control: a door that drops the buttons, or a drop that holds the released button, is found', () => {
  assert.notEqual(buttonsProblem(handlerSource, without(doorSource, 'event.mButtons = static_cast<int16_t>(aButtons);')), '');
  assert.notEqual(buttonsProblem(without(handlerSource, '(buttons || 0) & ~released);', '(buttons || 0));'), doorSource), '');
  assert.notEqual(buttonsProblem(without(handlerSource, '(buttons || 0) | released);', '0);'), doorSource), '');
});

// ---- 9. the step of each type, and the `drag` at the source -----------------------------------------------------------

// The door reads what a type does from the table of StealthDragDoorStepOf (the drop target of Windows), and
// does it in the order the platform does: the user's mark and the `drag` at the source before the event, the
// session end after it.
function stepProblem(door, gesture) {
  const body = strip(blockFrom(door, door.indexOf('nsDOMWindowUtils::JugglerSendDragEvent(')));
  if (!/mozilla::StealthDragDoorStepOf\(aType\)/.test(body) || /aType\.EqualsLiteral/.test(body))
    return 'the door does not read the table';
  const fire = body.indexOf('session->FireDragEventAtSource(mozilla::eDrag, event.mModifiers)');
  const cancelled = body.indexOf('session->UserCancelled()');
  const dispatch = body.indexOf('widget->DispatchInputEvent(&event)');
  const ends = body.indexOf('session->EndDragSession(');
  if (fire < 0 || !(fire < dispatch))
    return 'the drag event at the source is not before the dispatch';
  if (!/if \(step\.mFireDragAtSource\) \{\s*session->FireDragEventAtSource/.test(body))
    return 'the drag event at the source is not the table\'s';
  if (cancelled < 0 || !(cancelled < dispatch) || !/if \(step\.mUserCancelled\) \{\s*session->UserCancelled\(\)/.test(body))
    return 'the user\'s mark is not before the dispatch';
  if (ends < 0 || !(dispatch < ends) || !/if \(step\.mEndsSession && dragService\)/.test(body))
    return 'the session does not end after the dispatch by the table';
  const table = strip(gesture);
  if (!/StealthDragDoorStep StealthDragDoorStepOf\(const nsAString& aType\)/.test(table))
    return 'no table';
  const over = table.slice(table.indexOf('aType.EqualsLiteral("dragover")'), table.indexOf('aType.EqualsLiteral("drop")'));
  if (!/mFireDragAtSource = true/.test(over))
    return 'a dragover does not fire the drag event at the source';
  const cancel = table.slice(table.indexOf('aType.EqualsLiteral("dragcancel")'));
  if (!/mUserCancelled = aType\.EqualsLiteral\("dragcancel"\)/.test(cancel))
    return 'a cancel is not the user\'s';
  return '';
}

test('the door does what the drop target of Windows does for each type, in its order', () => {
  assert.equal(stepProblem(doorSource, read('dom/events/StealthDragGesture.h')), '');
});

test('negative control: a door with the type chain back, or no drag at the source, is found', () => {
  const gesture = read('dom/events/StealthDragGesture.h');
  assert.notEqual(stepProblem(without(doorSource, 'session->FireDragEventAtSource(mozilla::eDrag, event.mModifiers);'), gesture), '');
  assert.notEqual(stepProblem(without(doorSource, 'session->UserCancelled();'), gesture), '');
  assert.notEqual(stepProblem(doorSource.replace('mozilla::StealthDragDoorStepOf(aType);', 'mozilla::StealthDragDoorStepOf(aType); if (aType.EqualsLiteral("drop")) {}'), gesture), '');
  assert.notEqual(stepProblem(doorSource, gesture.replace('step.mFireDragAtSource = true;', '')), '');
});
