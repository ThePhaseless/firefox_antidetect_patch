// RULE: no line of ours sits in a file of a contentaccessible chrome package.
//
// A chrome package registered with `contentaccessible=yes` (the `%  content global`
// and `%  content browser` lines of toolkit/content/jar.mn and browser/base/jar.mn,
// and the others of the tree) can be loaded by a web page as a script, a stylesheet
// or a document, and a page then reads the source. The files of those packages
// must be what the retail Firefox ships, byte for byte, or the page reads a
// difference (the release gate assert_page_surface_is_stock refuses the package,
// an hour into a candidate). A map, an import or a hook of ours goes where the
// parent receives the value: a resource:// module, an actor parent in a package that
// is not contentaccessible, or C++.
//
// The test reads every jar.mn of the tree, takes the packages registered
// contentaccessible, resolves the source file of every entry in them, and fails if
// a file holds `Stealth` or `STEALTH-HOOK`. It needs no build and no browser.
//
// Negative control: the same reader on a copy of a jar.mn and of a file in which a
// contentaccessible file holds a Stealth line fails; the same line in a package
// that is not contentaccessible does not.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');

// The prefixes (`content/global/`, `res/`) that the jar.mn registrations of a
// package make contentaccessible: `%  content global %content/global/ contentaccessible=yes`.
function accessiblePrefixes(jarTexts) {
  const prefixes = new Set();
  for (const text of jarTexts.values()) {
    for (const line of text.split('\n')) {
      const m = /^%\s+\w+\s+\S+\s+%(\S+)\s+(?:.*\s)?contentaccessible=yes\b/.exec(line);
      if (m) prefixes.add(m[1]);
    }
  }
  return prefixes;
}

// The entries of one jar.mn: { dest, sources } with the candidate source paths
// (relative to the tree) of each, in the order the jar maker would take them.
function entriesOf(jarFile, text) {
  const dir = path.posix.dirname(jarFile);
  const out = [];
  for (const raw of text.split('\n')) {
    if (/^\s*(#|%|@)/.test(raw) || /^\S+\.jar:/.test(raw)) continue;
    const m = /^[*\s]\s*(?:\*\s*)?(\S+)(?:\s+\((\S+)\))?\s*$/.exec(raw);
    if (!m || !m[1].includes('/')) continue;
    const dest = m[1];
    const sources = [];
    if (m[2]) {
      sources.push(m[2].startsWith('/') ? m[2].slice(1) : path.posix.join(dir, m[2]));
    } else {
      const parts = dest.split('/');
      for (let skip = 0; skip < parts.length; skip++) sources.push(path.posix.join(dir, parts.slice(skip).join('/')));
    }
    out.push({ dest, sources });
  }
  return out;
}

// The files of contentaccessible packages that hold a line of ours:
// ["file: first matching line", ...], and how many files were read.
function stealthInAccessibleFiles(jarTexts, readSource) {
  const prefixes = accessiblePrefixes(jarTexts);
  const found = [];
  const read = new Set();
  for (const [jarFile, text] of jarTexts) {
    for (const entry of entriesOf(jarFile, text)) {
      if (![...prefixes].some(prefix => entry.dest.startsWith(prefix))) continue;
      for (const source of entry.sources) {
        const body = readSource(source);
        if (body === null) continue;
        read.add(source);
        const line = body.split('\n').find(l => /Stealth|STEALTH-HOOK/.test(l));
        if (line) found.push(`${source}: ${line.trim().slice(0, 120)}`);
        break;
      }
    }
  }
  return { found, read: read.size, prefixes: [...prefixes] };
}

// Every jar.mn of the tree, read from the files (the tree the checks job
// materializes is not always a git checkout).
function jarFiles(dir, out = []) {
  for (const entry of fs.readdirSync(path.join(TREE, dir), { withFileTypes: true })) {
    const rel = dir ? `${dir}/${entry.name}` : entry.name;
    if (entry.isDirectory()) {
      if (!['.git', 'node_modules', 'third_party', 'test', 'tests', 'testing', 'obj'].includes(entry.name)) jarFiles(rel, out);
    } else if (entry.name === 'jar.mn') {
      out.push(rel);
    }
  }
  return out;
}

function treeJarTexts() {
  return new Map(jarFiles('').map(f => [f, fs.readFileSync(path.join(TREE, f), 'utf8')]));
}

function readTreeSource(file) {
  try {
    const full = path.join(TREE, file);
    return fs.statSync(full).isFile() && fs.statSync(full).size < (1 << 24) ? fs.readFileSync(full, 'utf8') : null;
  } catch {
    return null;
  }
}

test('the contentaccessible packages of the tree are read, with their files', () => {
  const { prefixes, read } = stealthInAccessibleFiles(treeJarTexts(), readTreeSource);
  assert.ok(prefixes.includes('content/global/') && prefixes.includes('content/browser/'), `the packages: ${prefixes.join(' ')}`);
  assert.ok(read > 500, `the files of those packages were read (${read})`);
});

test('no file of a contentaccessible chrome package holds a line of ours', () => {
  const { found } = stealthInAccessibleFiles(treeJarTexts(), readTreeSource);
  assert.deepEqual(found, [], 'move the line to where the parent receives the value: a resource:// module, an actor parent outside these packages, or C++');
});

test('the two files that the second candidate was refused for are named by the reader', () => {
  const jars = treeJarTexts();
  const entries = [...jars].flatMap(([file, text]) => entriesOf(file, text));
  const dests = new Map(entries.map(e => [e.dest, e.sources]));
  assert.ok((dests.get('content/browser/browser.js') || []).includes('browser/base/content/browser.js'));
  assert.ok((dests.get('content/global/elements/browser-custom-element.mjs') || []).includes('toolkit/content/widgets/browser-custom-element.mjs'));
});

test('negative control: a Stealth line in a file of a contentaccessible package is found, in another package it is not', () => {
  const jars = new Map([
    ['x/jar.mn', 'x.jar:\n%  content xa %content/xa/ contentaccessible=yes\n   content/xa/page.js  (content/page.js)\n   content/xa/plain.js\n\n%  content xb %content/xb/\n   content/xb/other.js  (content/other.js)\n'],
  ]);
  const files = new Map([
    ['x/content/page.js', 'var a = 1;\nvar { StealthScreenXDevPxToReal } = ChromeUtils.importESModule("resource://gre/modules/StealthScreenMap.sys.mjs");  // STEALTH-HOOK(a/b/c)\n'],
    ['x/content/other.js', 'x = StealthMap(x);\n'],
    ['x/content/xa/plain.js', 'fine();\n'],
  ]);
  const read = file => (files.has(file) ? files.get(file) : null);
  const { found, read: count } = stealthInAccessibleFiles(jars, read);
  assert.equal(count, 2, 'page.js and plain.js are read, other.js is not in a contentaccessible package');
  assert.equal(found.length, 1);
  assert.match(found[0], /^x\/content\/page\.js: var \{ StealthScreenXDevPxToReal/);
  files.set('x/content/page.js', 'var a = 1;\n');
  assert.deepEqual(stealthInAccessibleFiles(jars, read).found, []);
});
