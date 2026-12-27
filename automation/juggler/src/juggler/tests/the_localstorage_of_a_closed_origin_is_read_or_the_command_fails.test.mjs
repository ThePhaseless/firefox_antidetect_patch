// Browser.getLocalStorage with the real LocalStorageReader.js on doubles of the three services it asks.
// An origin with no localStorage is left out; every other failure fails the command and names the origin: an empty answer
// for an origin that holds data would lose half a saved session without a word.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const Cr = { NS_ERROR_FAILURE: 0x80004005, NS_ERROR_ABORT: 0x80004004 };

// `origins`: origin -> {items} when preload works, {refuses: code} when it does not. `files`: the data.sqlite that exist.
function reader(origins, files = []) {
  const manager = {
    async preload(principal) {
      const { refuses } = origins[principal.url];
      if (refuses)
        throw Object.assign(new Error('refused'), { result: refuses });
    },
    async getState(principal) { return origins[principal.url].items; },
  };
  const scope = {
    Cr, Ci: { nsILocalStorageManager: {} },
    PathUtils: { profileDir: '/profile', join: (...parts) => parts.join('/') },
    IOUtils: { exists: async file => files.includes(file) },
    Services: {
      io: { newURI: url => url },
      scriptSecurityManager: {
        createContentPrincipal: (url, { userContextId }) =>
          ({ url, origin: url + (userContextId ? `^userContextId=${userContextId}` : '') }),
      },
      domStorageManager: { QueryInterface: () => manager },
      prefs: { getStringPref: (name, fallback) => fallback },
    },
  };
  vm.createContext(scope);
  const source = fs.readFileSync(path.join(ROOT, 'LocalStorageReader.js'), 'utf8').replace(/^export /gm, '');
  vm.runInContext(source + '\n;globalThis.read = readLocalStorage;', scope);
  return async (userContextId, asked) => JSON.parse(JSON.stringify(await scope.read(userContextId, asked)));
}

const FILE = '/profile/storage/default/https+++a.test+8443^userContextId=7/ls/data.sqlite';

test('the origins that hold something are answered in the order they were asked', async () => {
  const read = reader({
    'https://b.test': { items: { second: '2' } },
    'https://empty.test': { items: {} },
    'https://a.test': { items: { first: '1' } },
  });
  assert.deepEqual(await read(7, ['https://b.test', 'https://empty.test', 'https://a.test']), [
    { origin: 'https://b.test', localStorage: [{ name: 'second', value: '2' }] },
    { origin: 'https://a.test', localStorage: [{ name: 'first', value: '1' }] },
  ]);
});

test('an origin that Firefox refuses and has no data.sqlite holds nothing', async () => {
  const read = reader({ 'https://a.test:8443': { refuses: Cr.NS_ERROR_FAILURE } });
  assert.deepEqual(await read(7, ['https://a.test:8443']), []);
});

test('an origin that Firefox refuses and has a data.sqlite fails the command by name', async () => {
  const read = reader({ 'https://a.test:8443': { refuses: Cr.NS_ERROR_FAILURE } }, [FILE]);
  await assert.rejects(read(7, ['https://a.test:8443']), /localStorage of https:\/\/a\.test:8443/);
});

test('any other refusal fails the command by name, data.sqlite or not', async () => {
  const read = reader({ 'https://a.test': { refuses: Cr.NS_ERROR_ABORT } });
  await assert.rejects(read(0, ['https://a.test']), /localStorage of https:\/\/a\.test/);
});
