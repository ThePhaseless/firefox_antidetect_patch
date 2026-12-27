/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Browser.setLocalStorage: new_context(storage_state=...) and set_storage_state(). Each origin is restored as Playwright
// restores it (server/browserContext.ts:667-704 of 1.61, setStorageState; injected storageScript.ts restore): its service workers are
// unregistered, its IndexedDB is deleted, its localStorage is cleared and then written. Playwright does it from a blank page
// at the origin; here the parent does it, so no page is made and nothing is requested. sessionStorage is not touched: that
// blank page is a new one, so Playwright's clear reaches no page that is open.
//
// An open page of the origin gets the `storage` events that another tab writing the same values gives, with `url` the origin
// and a slash. The clear and the writes of one origin are made in one turn, so Firefox takes them in one checkpoint
// (dom/localstorage/LSSnapshot.cpp, the stable state callback): no page reads half of them.

let browser = null;

// createStorage wants a window (dom.storage.client_validation). This one has no tab and no chrome window, so no list of pages
// or windows has it. It is made once and closed with the browser. The parent side of localStorage does not check the client
// of an actor of its own process in a release build; a debug build would refuse it (dom/localstorage/ActorsParent.cpp:6446).
function writerWindow() {
  browser ??= Services.appShell.createWindowlessBrowser(/* isChrome */ true);
  return browser.document.defaultView;
}

export function closeLocalStorageWriter() {
  browser?.close();
  browser = null;
}

async function unregisterServiceWorkers(principal) {
  const manager = Cc['@mozilla.org/serviceworkers/manager;1'].getService(Ci.nsIServiceWorkerManager);
  const registrations = manager.getAllRegistrations();
  const pending = [];
  for (let i = 0; i < registrations.length; i++) {
    const registration = registrations.queryElementAt(i, Ci.nsIServiceWorkerRegistrationInfo);
    if (registration.principal.origin !== principal.origin)
      continue;
    pending.push(new Promise((resolve, reject) => manager.unregister(registration.principal, {
      QueryInterface: ChromeUtils.generateQI(['nsIServiceWorkerUnregisterCallback']),
      unregisterSucceeded: resolve,
      unregisterFailed: () => reject(new Error(`cannot unregister the service worker of ${registration.scope}`)),
    }, registration.scope)));
  }
  await Promise.all(pending);
}

function deleteIndexedDB(principal) {
  return new Promise((resolve, reject) => {
    Services.qms.clearStoragesForClient(principal, 'idb').callback = request => request.resultCode === Cr.NS_OK
        ? resolve() : reject(new Error(`cannot delete IndexedDB, error 0x${request.resultCode.toString(16)}`));
  });
}

// The origins in the order given; the first one that fails stops the command and is named.
export async function writeLocalStorage(userContextId, origins) {
  for (const {origin, localStorage} of origins) {
    try {
      const principal = Services.scriptSecurityManager.createContentPrincipal(
          Services.io.newURI(origin), userContextId ? {userContextId} : {});
      await unregisterServiceWorkers(principal);
      await deleteIndexedDB(principal);
      // Nothing is awaited from here to the last write: see the head of the file.
      const storage = Services.domStorageManager.createStorage(writerWindow(), principal, principal, origin + '/');
      storage.clear();
      for (const {name, value} of localStorage)
        storage.setItem(name, value);
    } catch (error) {
      throw new Error(`Cannot set the storage of ${origin}: ${error.message || error}`);
    }
  }
}
