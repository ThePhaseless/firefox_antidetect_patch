// The response headers the client is told, against the source the engine runs.
//
// Gecko folds a repeated header into one value, so a client saw one "X-A: 1, 2" where the server had sent two lines.
// The channel also keeps the lines as they arrived; they are what is reported, except where the folded value says
// something else (a 304 updating a cached response, a header set by the browser).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(ROOT, 'NetworkObserver.js'), 'utf8').replace(/\r\n/g, '\n');

// The source of a function, from its header to the brace that closes it.
function functionOf(name) {
  const at = source.indexOf('function ' + name + '(');
  assert.ok(at >= 0, name + ' is in the source');
  const open = source.indexOf('{', source.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < source.length; i++) {
    if (source[i] === '{') depth++;
    else if (source[i] === '}' && --depth === 0)
      return source.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + name);
}

const headersTold = (inForce, received) => {
  const responseHead = new Function(
      [functionOf('receivedHeaders'), functionOf('responseHead'), 'return responseHead;'].join('\n'))();
  const visit = rows => visitor => rows.forEach(([name, value]) => visitor.visitHeader(name, value));
  return responseHead({
    responseStatus: 200, responseStatusText: 'OK',
    visitResponseHeaders: visit(inForce),
    visitOriginalResponseHeaders: visit(received),
  }).headers.map(({name, value}) => [name, value]);
};

test('a repeated header is told line by line, in the order of arrival', () => {
  const lines = [['X-A', '1'], ['Set-Cookie', 'a=1'], ['x-a', '2'], ['Set-Cookie', 'b=2']];
  assert.deepEqual(headersTold([['X-A', '1, 2'], ['Set-Cookie', 'a=1\nb=2']], lines), lines);
});

test('a header that takes one value keeps every line the server sent', () => {
  const lines = [['Content-Type', 'text/html'], ['Content-Type', 'text/plain']];
  assert.deepEqual(headersTold([['Content-Type', 'text/html']], lines), lines);
});

test('a header a 304 updated or added is told with the value in force', () => {
  const told = headersTold([['ETag', '"1"'], ['Cache-Control', 'max-age=9'], ['Date', 'today']],
                           [['ETag', '"1"'], ['Cache-Control', 'max-age=0']]);
  assert.deepEqual(told, [['ETag', '"1"'], ['Cache-Control', 'max-age=9'], ['Date', 'today']]);
});

test('a line Gecko took off the response is not told', () => {
  assert.deepEqual(headersTold([['X-A', '1']], [['X-A', '1'], ['X-Gone', '2']]), [['X-A', '1']]);
});
