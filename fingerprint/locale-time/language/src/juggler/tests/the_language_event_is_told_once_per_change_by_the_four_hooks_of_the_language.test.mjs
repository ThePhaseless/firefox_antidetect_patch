// The event languagechange is said once per change of the languages a page resolves, from the field of the context, in windows and workers
// (StealthSessionDeclaration.h, StealthWorkerDeclaration.h, run by the gtest suites of dom/base and dom/workers). Four lines of Mozilla's
// files carry it: the announce at the end of the DidSet of the field (BrowsingContext.cpp), the early return of the pref observer of the
// window that leaves the event to the field, the include of that declaration (nsGlobalWindowInner.cpp), and the scope of the event in the
// update of the languages of a worker (WorkerPrivate.cpp).
//
// Source guards: each test goes red when its one line of hook goes or moves out of its place; the include goes red when it is inside
// the block of includes of Mozilla (no blank line before it).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const LANGUAGE = '// STEALTH-HOOK(fingerprint/locale-time/language)';
const WORKERS = '// STEALTH-HOOK(fingerprint/locale-time/workers)';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

test('the DidSet of the language of the context announces the change as its last statement', () => {
  const fn = body(read('docshell/base/BrowsingContext.cpp'), 'void BrowsingContext::DidSet(FieldIndex<IDX_LanguageOverride>,');
  assert.ok(
    fn.endsWith(`  StealthAnnounceLanguageOfTheContext(this, aOldValue, languageOverride);  ${LANGUAGE}\n}\n`),
    'the announce is the last statement of the DidSet'
  );
  assert.equal(fn.match(/StealthAnnounceLanguageOfTheContext\(/g).length, 1);
});

test('the pref observer of the window leaves the languagechange event to the field of the context', () => {
  const fn = body(read('dom/base/nsGlobalWindowInner.cpp'), 'nsresult nsGlobalWindowInner::Observe(nsISupports* aSubject, const char* aTopic,');
  const hook = `    if (StealthPrefLanguageEventIsTheFields(this, !IsCurrentInnerWindow())) {  ${LANGUAGE}\n      return NS_OK;\n    }\n`;
  assert.ok(fn.includes(hook), 'the early return of the hook');
  assert.ok(fn.indexOf(hook) < fn.indexOf('u"languagechange"_ns'), 'the return comes before the event is made');
  assert.equal(fn.match(/StealthPrefLanguageEventIsTheFields\(/g).length, 1);
});

test('the include of the declaration is after the block of includes of Mozilla, with a blank line before it', () => {
  const lines = read('dom/base/nsGlobalWindowInner.cpp').split('\n');
  const at = lines.indexOf(`#include "mozilla/dom/StealthSessionDeclaration.h"  ${LANGUAGE}`);
  assert.ok(at > 0, 'the include of the hook');
  assert.equal(lines[at - 1], '', 'a blank line before the include');
});

test('the update of the languages of a worker opens the scope of the languagechange event as its first statement', () => {
  const fn = body(read('dom/workers/WorkerPrivate.cpp'), 'void WorkerPrivate::UpdateLanguageOverrideInternal(');
  const open = fn.indexOf('{\n') + 2;
  assert.ok(
    fn.slice(open).startsWith(`  StealthWorkerLanguageEventScope stealthLanguageEvent(this, aLanguageOverride);  ${WORKERS}\n`),
    'the scope is the first statement'
  );
  assert.equal(fn.match(/StealthWorkerLanguageEventScope /g).length, 1);
});
