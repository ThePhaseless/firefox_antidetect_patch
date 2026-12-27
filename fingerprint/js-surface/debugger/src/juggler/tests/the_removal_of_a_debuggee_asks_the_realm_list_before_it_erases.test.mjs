// A debuggee added in stealth mode has no entry in the debugger vector of its realm, so the removal asks the vector first
// (StealthDebuggerListed, StealthDebugger.h): Mozilla's erase takes for granted that the entry is there, and without the question it
// takes another entry, or one of an empty vector. One line of Debugger.cpp carries it.
//
// Source guard: red when the line goes or moves away from the erase. The behaviour is in the gtest suite StealthDebugger
// (devtools/shared/heapsnapshot/tests/gtest/TestStealthDebugger.cpp).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const DEBUGGER = '// STEALTH-HOOK(fingerprint/js-surface/debugger)';

test('the removal of a debuggee erases from the debuggers of its realm only after asking that the entry is there', () => {
  const text = read('js/src/debugger/Debugger.cpp');
  const from = text.indexOf('void Debugger::removeDebuggeeGlobal(');
  assert.ok(from >= 0, 'removeDebuggeeGlobal');
  const fn = text.slice(from, text.indexOf('\n}\n', from) + 3);
  const hook =
    `  if (mozilla::StealthDebuggerListed(globalDebuggersVector, this))  ${DEBUGGER}\n` +
    '  globalDebuggersVector.erase(\n' +
    '      findDebuggerInVector(this, &globalDebuggersVector));\n';
  assert.ok(fn.includes(hook), 'the question is the line before the erase from the list of the realm');
  assert.equal(fn.match(/StealthDebuggerListed\(/g).length, 1);
  assert.equal(fn.match(/globalDebuggersVector\.erase\(/g).length, 1);
});
