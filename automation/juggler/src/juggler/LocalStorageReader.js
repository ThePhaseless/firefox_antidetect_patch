/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Browser.getLocalStorage: the localStorage of origins that no frame shows any more, for storage_state(). The parent asks the
// datastore of Firefox (preload, then getState): no window, no navigation, no storage event, nothing is created.
//
// preload answers NS_ERROR_FAILURE for an origin with no localStorage, because there is no directory to open
// (dom/localstorage/ActorsParent.cpp, DirectoryLockFailed), and with the same code for every other failure to open or read it.
// The data.sqlite of the origin tells the two apart: with no file there is nothing to read, with a file the command fails and
// names the origin. The folder of the origin is named as QuotaManager names it (dom/quota/SanitizationUtils.cpp).

const FILE_ILLEGAL = /[/:*?"<>|\\]/g;

async function hasLocalStorageFile(principal) {
  // The folder of the profile that holds the storages (dom/quota/ActorsParent.cpp, gStorageName).
  const storage = Services.prefs.getStringPref('dom.quotaManager.storageName', 'storage');
  return IOUtils.exists(PathUtils.join(PathUtils.profileDir, storage, 'default',
      principal.origin.replace(FILE_ILLEGAL, '+'), 'ls', 'data.sqlite'));
}

async function readOrigin(principal) {
  const manager = Services.domStorageManager.QueryInterface(Ci.nsILocalStorageManager);
  try {
    await manager.preload(principal);
  } catch (error) {
    if (error.result !== Cr.NS_ERROR_FAILURE || await hasLocalStorageFile(principal))
      throw error;
    return [];
  }
  return Object.entries(await manager.getState(principal)).map(([name, value]) => ({name, value}));
}

// The origins that hold something, in the order they were asked.
export async function readLocalStorage(userContextId, origins) {
  const result = [];
  for (const origin of origins) {
    try {
      const principal = Services.scriptSecurityManager.createContentPrincipal(
          Services.io.newURI(origin), userContextId ? {userContextId} : {});
      const localStorage = await readOrigin(principal);
      if (localStorage.length)
        result.push({origin, localStorage});
    } catch (error) {
      throw new Error(`Cannot read the localStorage of ${origin}: ${error.message || error}`);
    }
  }
  return result;
}
