// The model of the engine's rule in the tests of Juggler answers as the table of the gtest of that rule.
//
// _exit_reflex.mjs models StealthNameGoesToTheProxy (netwerk/base/StealthRoute.cpp) for every test that runs SessionRoute.js on stubs.
// Nothing tied the model to the C++: a change of the rule in one of them would leave the other, and every test above the model, green.
// The gtest TheNameGoesToTheProxyWhereTheRoadSendsItAndNowhereElse (netwerk/test/gtest/TestStealthRoute.cpp) holds the table of the
// rule, one literal row per case ({"<entry>", <true|false>, Told::k<...>},), between the markers BEGIN-TABLE / END-TABLE, and checks the
// C++ against it. This test reads that same text and checks the model against it, so the two cannot diverge without a red:
//   - every line between the markers is a row, a comment, a blank line, or the opening / closing line of the array: any other line
//     fails the test (a row written in another form is never skipped in silence);
//   - the rows are exactly kRowsOfTheTable;
//   - every canonical entry (4 kinds of proxy x 4 subsets of the forms x 3 sets of families, in the order roadEntry writes
//     the tokens) is in the table, for a name and for the DoH server, once each;
//   - for every row the model answers as the table says, and throws for a row that is malformed.
// Red on: a rule of the C++ changed in the table and not in the model (or the reverse), a row cut from the table, a row in a form this
// test cannot read. The control is in the same test: two altered models (one that ignores `address` for a name, one that drops the `v4`
// condition for the DoH server) are told apart from the table by at least one row each.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { nameGoesToTheProxy } from './_exit_reflex.mjs';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const GTEST = 'netwerk/test/gtest/TestStealthRoute.cpp';
const BEGIN = '// BEGIN-TABLE(the name goes to the proxy)';
const END = '// END-TABLE(the name goes to the proxy)';

const source = fs.readFileSync(path.join(TREE, GTEST), 'utf8');

// The table of the gtest: its rows as {entry, theDoHServer, answer, line}.
function readTable() {
  const lines = source.split(/\r?\n/);
  const begins = lines.flatMap((l, i) => (l.trim() === BEGIN ? [i] : []));
  const ends = lines.flatMap((l, i) => (l.trim() === END ? [i] : []));
  assert.equal(begins.length, 1, `${GTEST} has one ${BEGIN}`);
  assert.equal(ends.length, 1, `${GTEST} has one ${END}`);
  assert.ok(begins[0] < ends[0], 'the table begins before it ends');
  const rows = [];
  for (let i = begins[0] + 1; i < ends[0]; i++) {
    const text = lines[i].trim();
    if (text === '' || text.startsWith('//'))
      continue;
    if (/^static constexpr Row \w+\[\] = \{$/.test(text) || text === '};')
      continue;
    const m = text.match(/^\{"([^"\\]*)", (true|false), Told::(kTheName|kNotTheName|kMalformed)\},$/);
    assert.ok(m, `${GTEST}:${i + 1}: a line between the markers that is not a row, a comment or the array: ${lines[i]}`);
    rows.push({ entry: m[1], theDoHServer: m[2] === 'true', answer: m[3], line: i + 1 });
  }
  return rows;
}

// The rows the gtest expects: the model is checked as it is given, and a throw is a malformed row.
function answerOf(model, row) {
  try {
    return model(row.entry, row.theDoHServer) ? 'kTheName' : 'kNotTheName';
  } catch {
    return 'kMalformed';
  }
}

function differences(model, rows) {
  return rows.filter(row => answerOf(model, row) !== row.answer);
}

// Every canonical entry, tokens in the order of roadEntry (TrrPrefs.js): kind, name, address,  v4, v6:<address>. The address
// is the one the table of the gtest uses.
const V6 = 'v6:2001:db8::1';
function canonicalEntries() {
  const entries = [];
  for (const kind of ['', 'http', 'socks4', 'socks5'])
    for (const forms of [[], ['name'], ['address'], ['name', 'address']])
      for (const families of [['v4'], [V6], ['v4', V6]])
          entries.push([...(kind ? [kind] : []), ...forms, ...families].join(','));
  return entries;
}

test('the model of the engine rule answers as the table of its gtest', () => {
  const rows = readTable();

  const declared = source.match(/constexpr size_t kRowsOfTheTable = (\d+);/);
  assert.ok(declared, `${GTEST} declares kRowsOfTheTable`);
  assert.equal(rows.length, Number(declared[1]), 'the rows read are exactly the rows the table declares');

  const count = new Map();
  for (const row of rows) {
    const key = `${row.entry}|${row.theDoHServer}`;
    count.set(key, (count.get(key) ?? 0) + 1);
  }
  const canonical = canonicalEntries();
  assert.equal(canonical.length, 48);
  for (const entry of canonical)
    for (const theDoHServer of [false, true])
      assert.equal(count.get(`${entry}|${theDoHServer}`), 1, `[${entry}] ${theDoHServer ? 'the DoH server' : 'a name'} is in the table once`);

  assert.ok(rows.some(row => row.answer === 'kMalformed'), 'the table has malformed rows');
  assert.ok(rows.some(row => row.answer === 'kTheName'), 'the table has rows where the name goes to the proxy');
  assert.ok(rows.some(row => row.answer === 'kNotTheName'), 'the table has rows where it does not');

  for (const row of rows)
    assert.equal(answerOf(nameGoesToTheProxy, row), row.answer,
      `${GTEST}:${row.line}: [${row.entry}] ${row.theDoHServer ? 'the DoH server' : 'a name'}`);

  // The control: a model that ignores `address` for a name, and one that drops `v4` from the condition of the DoH server, are
  // not the table. Only the roads count here: dropsV4 never throws, so a malformed row would tell it apart for nothing.
  const ignoresAddress = (entry, theDoHServer) => {
    const road = entry.split(',');
    const forged = road.filter(t => t !== 'address').join(',');
    return nameGoesToTheProxy(forged, theDoHServer);
  };
  const dropsV4 = (entry, theDoHServer) => {
    if (!theDoHServer)
      return nameGoesToTheProxy(entry, false);
    const road = entry.split(',');
    const kind = road.find(t => ['http', 'socks4', 'socks5'].includes(t));
    return !!kind && kind !== 'socks4' && !road.includes('address');
  };
  const roads = rows.filter(row => row.answer !== 'kMalformed');
  const forName = roads.filter(row => !row.theDoHServer);
  const forServer = roads.filter(row => row.theDoHServer);
  assert.ok(differences(ignoresAddress, forName).length > 0, 'a model that ignores `address` for a name differs from the table');
  assert.ok(differences(dropsV4, forServer).length > 0, 'a model that drops `v4` for the DoH server differs from the table');
});
