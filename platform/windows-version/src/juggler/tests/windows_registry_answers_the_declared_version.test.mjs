// The registry values of the version of Windows (CurrentBuild,
// CurrentBuildNumber, UBR of HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion)
// answer the declaration STEALTHFOX_WINDOWS_VERSION, like the process
// environment block does (toolkit/xre/StealthWindowsVersion.h): the guard at
// the head of WindowsRegistry.readRegKey (toolkit/modules/WindowsRegistry.sys.mjs)
// and our file toolkit/modules/StealthWindowsVersion.sys.mjs, run from their
// real text on stubs, with a negative control (the same head with the guard cut
// out answers what the registry says).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');

const LOCAL_MACHINE = 0x80000002;
const CURRENT_USER = 0x80000001;
const KEY = 'SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion';
const REGISTRY = { registry: 'the host' };
const DECLARED = '10.0.26200.9711';

// Our module, from its real text: the exports become members of module.exports.
function load({ variable = DECLARED, build = '26200', throwing = false } = {}) {
  const src = read('toolkit/modules/StealthWindowsVersion.sys.mjs')
    .replace(/^export /gm, '') +
    '\nmodule.exports = { stealthDeclaresWindowsVersionValue, stealthWindowsVersionValue };\n';
  const sandbox = {
    module: { exports: {} },
    Ci: { nsIWindowsRegKey: { ROOT_KEY_LOCAL_MACHINE: LOCAL_MACHINE } },
    Services: {
      env: { get: name => (name === 'STEALTHFOX_WINDOWS_VERSION' && variable !== null ? variable : '') },
      sysinfo: {
        getProperty(name) {
          if (throwing) throw new Error('no such property');
          assert.equal(name, 'build');
          return build;
        },
      },
    },
  };
  vm.runInNewContext(src, sandbox);
  return sandbox.module.exports;
}

// The head of readRegKey: from its signature to the first statement of
// Mozilla's, so that what runs is what the hook put there.
function headOfReadRegKey() {
  const text = read('toolkit/modules/WindowsRegistry.sys.mjs');
  const header = '  readRegKey(aRoot, aPath, aKey, aRegistryNode = 0) {\n';
  const start = text.indexOf(header);
  assert.ok(start > 0, 'readRegKey is gone');
  const end = text.indexOf('    const kRegMultiSz = 7;', start);
  assert.ok(end > start, "Mozilla's first statement of readRegKey is gone");
  return text.slice(start + header.length, end);
}

// The head, run on our module and on a registry stub that answers REGISTRY.
function readRegKey(options, { cutGuard = false } = {}) {
  let body = headOfReadRegKey();
  if (cutGuard) {
    const cut = body.replace(/if \(stealth\w+\([^)]*\)\) \{[^}]*\}[^\n]*\n/, '');
    assert.notEqual(cut, body, 'no guard to cut');
    body = cut;
  }
  const m = load(options);
  const fn = vm.runInNewContext(
    `(function (aRoot, aPath, aKey, aRegistryNode = 0) {\n${body}\nreturn REGISTRY;\n})`,
    {
      REGISTRY,
      stealthDeclaresWindowsVersionValue: m.stealthDeclaresWindowsVersionValue,
      stealthWindowsVersionValue: m.stealthWindowsVersionValue,
    });
  return fn;
}

test('the three values of the version are the declared ones', () => {
  const read = readRegKey({});
  assert.strictEqual(read(LOCAL_MACHINE, KEY, 'CurrentBuild'), '26200');
  assert.strictEqual(read(LOCAL_MACHINE, KEY, 'CurrentBuildNumber'), '26200');
  assert.strictEqual(read(LOCAL_MACHINE, KEY, 'UBR'), 9711);
});

test('the key and the value names are read without regard to case, and with either view of the registry', () => {
  const read = readRegKey({});
  assert.strictEqual(read(LOCAL_MACHINE, KEY.toLowerCase(), 'currentbuild', 0x100), '26200');
  assert.strictEqual(read(LOCAL_MACHINE, KEY.toUpperCase(), 'UBR', 0x200), 9711);
});

test('every other root, key or value goes to the registry', () => {
  const read = readRegKey({});
  assert.equal(read(CURRENT_USER, KEY, 'UBR'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY + '\\Other', 'UBR'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, 'SOFTWARE\\Microsoft\\Windows\\CurrentVersion', 'CurrentBuild'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY, 'DisplayVersion'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY, 'ProductName'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY, 'CurrentBuildNumberX'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY, ''), REGISTRY);
});

test('with no declaration, or one that is not exactly 10.0.<build>.<ubr>, the registry answers', () => {
  for (const variable of [null, '', '10.0', '10.0.26200', '10.0.26200.9711x', ' 10.0.26200.1', '10.0.26200.1 ',
    '10.0.26200.1\n', '11.0.26200.1', '10.1.26200.1', '10.0.0.1', '10.0.65536.1', '10.0.26200.4294967296',
    '10.0.-1.1', '10.0.+1.1']) {
    const read = readRegKey({ variable });
    assert.equal(read(LOCAL_MACHINE, KEY, 'UBR'), REGISTRY, JSON.stringify(variable));
    assert.equal(read(LOCAL_MACHINE, KEY, 'CurrentBuild'), REGISTRY, JSON.stringify(variable));
  }
});

test('the limits of the grammar are the limits of the fields', () => {
  assert.strictEqual(readRegKey({ variable: '10.0.1.0', build: '1' })(LOCAL_MACHINE, KEY, 'UBR'), 0);
  assert.strictEqual(
    readRegKey({ variable: '10.0.65535.4294967295', build: '65535' })(LOCAL_MACHINE, KEY, 'UBR'), 4294967295);
});

test('a process that does not run the declared build (sysinfo says another) is answered by the registry', () => {
  for (const build of ['20348', '26100', '', 'x']) {
    const read = readRegKey({ build });
    assert.equal(read(LOCAL_MACHINE, KEY, 'UBR'), REGISTRY, build);
    assert.equal(read(LOCAL_MACHINE, KEY, 'CurrentBuild'), REGISTRY, build);
  }
  assert.equal(readRegKey({ throwing: true })(LOCAL_MACHINE, KEY, 'UBR'), REGISTRY);
});

test("negative control: without the guard the registry's value is what comes back", () => {
  const read = readRegKey({}, { cutGuard: true });
  assert.equal(read(LOCAL_MACHINE, KEY, 'CurrentBuild'), REGISTRY);
  assert.equal(read(LOCAL_MACHINE, KEY, 'UBR'), REGISTRY);
});
