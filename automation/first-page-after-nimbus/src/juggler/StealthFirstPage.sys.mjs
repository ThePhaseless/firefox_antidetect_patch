/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The order of the first page of a retail Firefox, for Browser.newPage.
//
// The first site a user opens in a retail Firefox loads after two things:
//
// - on the first launch of a profile (a Firefox started by its installer, with -first-startup), FirstStartup.init has
//   ended: it spins the event loop while Normandy, the first Nimbus update and the first-startup tasks run, and the
//   command line handler opens the first window only after it returns;
// - on every launch, ExperimentManager.onStartup has ended: it puts back the prefs of the experiments and rollouts the
//   profile is enrolled in. Normandy starts it once the first browser window is restored (sessionstore-windows-restored),
//   within a moment of that window and before a user can type an address.
//
// Juggler's command arrives earlier than both, so a page of the client would load with the prefs of a Firefox that
// Nimbus has not reached yet, and a page can read the difference (the family of its first connection follows a rollout
// pref). So the reply to Browser.newPage waits for the same two events: the end of FirstStartup before the window is
// created, the end of onStartup after it. Nothing here waits for a time.
//
// The two anchors, one line each in Mozilla's FirstStartup.sys.mjs and ExperimentAPI.sys.mjs, call
// stealthFirstStartupEnded and stealthExperimentManagerStarted. Both promises are made when this module is
// evaluated, so an anchor that runs before Juggler asks is not lost. FirstStartup and ExperimentAPI also run in
// background tasks and in xpcshell, where no window and no Juggler exist: the module does nothing at load but make
// the two promises, and an anchor only resolves one.

let firstStartupEnded;
const firstStartupEndedPromise = new Promise(resolve => {
  firstStartupEnded = resolve;
});

let experimentManagerStarted;
const experimentManagerStartedPromise = new Promise(resolve => {
  experimentManagerStarted = resolve;
});

// Called by the anchor in FirstStartup.init, right after the spin of the event loop has ended. Whatever the state
// (SUCCESS, TIMED_OUT, UNSUPPORTED), init has returned, and that is what the window waits for in a retail Firefox.
export function stealthFirstStartupEnded(state) {
  firstStartupEnded(state);
}

// Called by the anchor in ExperimentAPI's #init, right after ExperimentManager.onStartup has ended. The anchor sits
// after the try/catch, so it runs whether onStartup succeeded or failed: a failure is logged by Mozilla and
// nothing more is waited for.
export function stealthExperimentManagerStarted() {
  experimentManagerStarted();
}

// Before Juggler creates a window. Only the first launch of a profile has FirstStartup running (state IN_PROGRESS);
// with any other state the command line handler is not held by it and nothing is awaited. The window is then made in
// a task of its own, because a retail window is opened by the command line handler after init has returned and not
// from inside the continuation that init's end wakes.
export async function stealthBeforeFirstWindow() {
  const { FirstStartup } = ChromeUtils.importESModule("resource://gre/modules/FirstStartup.sys.mjs");
  if (FirstStartup.state !== FirstStartup.IN_PROGRESS) {
    return;
  }
  await firstStartupEndedPromise;
  await new Promise(resolve => Services.tm.dispatchToMainThread(resolve));
}

// After the window exists. The prefs of Nimbus are restored by onStartup, which runs only in a build with Normandy
// (the same switch ExperimentAPI is started by); without it there is nothing to wait for and no anchor would ever
// resolve the promise.
export async function stealthAfterWindow() {
  const { AppConstants } = ChromeUtils.importESModule("resource://gre/modules/AppConstants.sys.mjs");
  if (!AppConstants.MOZ_NORMANDY) {
    return;
  }
  await experimentManagerStartedPromise;
}
