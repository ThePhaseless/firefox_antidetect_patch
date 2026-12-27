// Browser.setLocalStorage with the real LocalStorageWriter.js on doubles of the services it asks: what is removed and written
// for each origin and in what order, nothing between the clear and the last write, and the one window of the writer, which is
// made once, closed with the browser and is neither a tab nor a chrome window.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

// `log` receives every call in order; a `refuse` origin fails its setItem.
function writer({ registrations = [], refuse = null } = {}) {
  const log = [];
  let windows = 0;
  const scope = {
    Cr: { NS_OK: 0 },
    Ci: { nsIServiceWorkerManager: {}, nsIServiceWorkerRegistrationInfo: {} },
    Cc: { '@mozilla.org/serviceworkers/manager;1': { getService: () => ({
      getAllRegistrations: () => ({ length: registrations.length, queryElementAt: i => registrations[i] }),
      unregister(principal, callback, scope_) {
        log.push(`unregister ${scope_}`);
        callback.unregisterSucceeded(true);
      },
    }) } },
    ChromeUtils: { generateQI: () => () => {} },
    Services: {
      io: { newURI: url => url },
      scriptSecurityManager: {
        createContentPrincipal: (url, { userContextId }) =>
          ({ origin: url + (userContextId ? `^userContextId=${userContextId}` : '') }),
      },
      qms: { clearStoragesForClient(principal, client) {
        log.push(`delete ${client} ${principal.origin}`);
        return { resultCode: 0, set callback(done) { queueMicrotask(() => done(this)); } };
      } },
      appShell: { createWindowlessBrowser(isChrome) {
        windows++;
        log.push(`window chrome=${isChrome}`);
        return { document: { defaultView: 'the window' }, close: () => log.push('window closed') };
      } },
      domStorageManager: { createStorage(window, principal, storagePrincipal, documentURI) {
        assert.equal(window, 'the window');
        assert.equal(principal, storagePrincipal);
        const at = documentURI;
        queueMicrotask(() => log.push(`turn ended ${at}`));
        return {
          clear: () => log.push(`clear ${at}`),
          setItem(name, value) {
            if (principal.origin.startsWith(refuse))
              throw new Error('quota');
            log.push(`set ${at} ${name}=${value}`);
          },
        };
      } },
    },
  };
  vm.createContext(scope);
  const source = fs.readFileSync(path.join(ROOT, 'LocalStorageWriter.js'), 'utf8').replace(/^export /gm, '');
  vm.runInContext(source + '\n;globalThis.write = writeLocalStorage; globalThis.close = closeLocalStorageWriter;', scope);
  return { log, write: scope.write, close: scope.close, windows: () => windows };
}

const registration = (origin, scope) => ({ principal: { origin }, scope });

test('an origin loses its service workers and IndexedDB, then is cleared and written in one turn', async () => {
  const w = writer({ registrations: [
    registration('https://a.test^userContextId=7', 'https://a.test/app/'),
    registration('https://a.test', 'https://a.test/default-jar/'),
    registration('https://other.test^userContextId=7', 'https://other.test/'),
  ] });
  await w.write(7, [{ origin: 'https://a.test', localStorage: [{ name: 'x', value: '1' }, { name: 'y', value: '2' }] }]);
  assert.deepEqual(w.log, [
    'unregister https://a.test/app/',
    'delete idb https://a.test^userContextId=7',
    'window chrome=true',
    'clear https://a.test/',
    'set https://a.test/ x=1',
    'set https://a.test/ y=2',
    'turn ended https://a.test/',
  ]);
});

test('an origin with nothing to write is cleared', async () => {
  const w = writer();
  await w.write(0, [{ origin: 'https://a.test', localStorage: [] }]);
  assert.deepEqual(w.log.filter(line => line.startsWith('clear') || line.startsWith('set')), ['clear https://a.test/']);
});

test('one window serves every origin and command, and the browser closes it', async () => {
  const w = writer();
  await w.write(0, [{ origin: 'https://a.test', localStorage: [] }, { origin: 'https://b.test', localStorage: [] }]);
  await w.write(0, [{ origin: 'https://c.test', localStorage: [] }]);
  assert.equal(w.windows(), 1);
  w.close();
  w.close();
  assert.deepEqual(w.log.filter(line => line === 'window closed'), ['window closed']);
});

test('no window is made by a browser that restores nothing', async () => {
  const w = writer();
  await w.write(0, []);
  w.close();
  assert.equal(w.windows(), 0);
});

test('a refused write fails the command and names the origin', async () => {
  const w = writer({ refuse: 'https://b.test' });
  await assert.rejects(w.write(0, [
    { origin: 'https://a.test', localStorage: [{ name: 'x', value: '1' }] },
    { origin: 'https://b.test', localStorage: [{ name: 'x', value: '1' }] },
  ]), /storage of https:\/\/b\.test: quota/);
});
