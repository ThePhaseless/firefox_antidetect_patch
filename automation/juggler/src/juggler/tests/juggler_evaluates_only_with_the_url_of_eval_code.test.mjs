// Mozilla names a script run through the debugger "debugger eval code" when the
// caller gives no url, and a page reads the name through Error.stack. Juggler
// gives the url of ordinary eval code at every call: there is one way in to the
// debugger's evaluation, and it is with _STEALTH_EVAL_OPTIONS. This is a check of
// that single way in, over every script of Juggler; it runs none of them.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const OPTIONS = '_STEALTH_EVAL_OPTIONS';

function scripts(dir) {
  return fs.readdirSync(dir, { withFileTypes: true }).flatMap(entry => {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory())
      return entry.name === 'tests' ? [] : scripts(full);
    return /\.m?js$/.test(entry.name) ? [full] : [];
  });
}

// The text between the parenthesis at `open` and the one that closes it; string literals are stepped over.
function argumentsAt(source, open) {
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    const c = source[i];
    if (c === '\'' || c === '"' || c === '`') {
      for (i++; i < source.length && source[i] !== c; i++) {
        if (source[i] === '\\')
          i++;
      }
    } else if (c === '(') {
      depth++;
    } else if (c === ')' && --depth === 0) {
      return source.slice(open + 1, i);
    }
  }
  throw new Error('unbalanced call');
}

function evaluations() {
  const calls = [];
  for (const file of scripts(ROOT)) {
    const source = fs.readFileSync(file, 'utf8');
    for (const m of source.matchAll(/\.(executeInGlobal|executeInGlobalWithBindings|evalWithBindings|eval)\(/g)) {
      calls.push({
        where: `${path.relative(ROOT, file)}:${source.slice(0, m.index).split('\n').length}`,
        args: argumentsAt(source, m.index + m[0].length - 1),
      });
    }
  }
  return calls;
}

test('every evaluation of Juggler goes in with the options whose url is "eval code"', () => {
  const calls = evaluations();
  assert.ok(calls.length > 0, 'no evaluation found: the search no longer sees Juggler\'s calls');
  assert.deepEqual(calls.filter(call => !call.args.includes(OPTIONS)).map(call => call.where), []);
  const runtime = fs.readFileSync(path.join(ROOT, 'content', 'Runtime.js'), 'utf8');
  assert.match(runtime, /^const _STEALTH_EVAL_OPTIONS = \{url: 'eval code'\};\r?$/m);
});
