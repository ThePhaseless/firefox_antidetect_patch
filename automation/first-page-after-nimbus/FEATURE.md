# automation/first-page-after-nimbus

Category: juggler
Prefs: none
Test: juggler/tests/the_reply_to_the_first_newpage_waits_for_the_first_startup_and_for_nimbus.test.mjs (the reply of `Browser.newPage` and the window wait for the two events, with a negative control for each; red on the old BrowserHandler.js), juggler/tests/the_end_of_first_startup_is_told_to_juggler_when_init_returns.test.mjs (Mozilla's FirstStartup.sys.mjs run in vm: the end is told once with SUCCESS, TIMED_OUT or UNSUPPORTED after the spin; negative control: the module without the anchor line tells nothing) and juggler/tests/the_end_of_onstartup_is_told_to_juggler_whether_it_succeeded_or_failed.test.mjs (Mozilla's ExperimentAPI.sys.mjs run in vm: the end is told once after onStartup, resolved or rejected, before the loader is enabled; same negative control); on the wrapper's dual-stack lab, the cells held-aaaa-cli46 and e1-permission read the family of the first connection against retail on a new profile started with -first-startup (red on 74)

## What it does

The first site a user opens in a retail Firefox loads after two things. First, on the first launch of a
profile, `FirstStartup.init` has ended (it spins the event loop while Normandy, the first Nimbus update and the
first-startup tasks run), and the command line handler opens the window only after it returns. Then, on every
launch, `ExperimentManager.onStartup` has ended: it puts back the prefs of Nimbus. Normandy starts it once the
first window is restored (`sessionstore-windows-restored`), before a user can type an address. Juggler's
`Browser.newPage` arrives earlier than both, so a page of the client would load with the prefs of a Firefox that
Nimbus has not reached yet, which a page can read.

Juggler waits for the first event before the window and for the second after the window, always on an event:

- Before the window, only while `FirstStartup.state` is `IN_PROGRESS` (first launch of a profile): the end of
  `FirstStartup.init`, then one main-thread task (`Services.tm.dispatchToMainThread`), so the window is opened
  after the command line has been handled. With any other state nothing is awaited.
- After the window, in a build with Normandy (`AppConstants.MOZ_NORMANDY`): the end of `ExperimentManager.onStartup`.
  The reply `{targetId}` comes after it. Without Normandy nothing is awaited.

Both promises are made when `juggler/StealthFirstPage.sys.mjs` is evaluated, so an anchor that runs before Juggler
asks is not lost. The module does nothing else at load: FirstStartup and ExperimentAPI also run in background tasks
and in xpcshell, where there is no window.

## Hooks in Mozilla files

- `toolkit/modules/FirstStartup.sys.mjs` (anchor): `ChromeUtils.importESModule("resource://gre/modules/juggler/StealthFirstPage.sys.mjs").stealthFirstStartupEnded(this._state);`, one added line right after the if/else that ends the spin of the event loop, before `if (AppConstants.MOZ_NORMANDY) {`. It runs when init has ended, whatever the state.
- `toolkit/components/nimbus/ExperimentAPI.sys.mjs` (anchor): `ChromeUtils.importESModule("resource://gre/modules/juggler/StealthFirstPage.sys.mjs").stealthExperimentManagerStarted();`, one added line right after the try/catch around `await this.manager.onStartup(extraContext)`, before `if (this.#firstStartupTimestamps) {`. The catch does not rethrow and `#init` has no return, so the line runs whether onStartup succeeded or failed. Mozilla's line is unchanged.
- `juggler/moz.build`: `"StealthFirstPage.sys.mjs"` in the list of modules packaged under `modules/juggler`.
- Alternatives rejected:
  - A wrap of `await this.manager.onStartup(extraContext)` (line 315): it would change Mozilla's line; an added line after the try/catch changes nothing of Mozilla's and also runs when onStartup fails.
  - The topic `shield-init-complete`: it comes only after the first Nimbus update, and on a FirstStartup timeout it comes after the retail window, so it is neither the moment onStartup ends nor the moment of the retail window.
  - Juggler's own command-line handler: its category name is shared with the remote agent, so a handler of ours would be one more entry in a category the remote agent owns, and it would not tell the end of onStartup.
  - A promise on every command: it is wider than needed; only the command that creates a window has an order to keep.

## Shape

chosen: hooks=2 files=2 removed=0 conflicts=0; a wrap of the `await` of `onStartup` in `ExperimentAPI.sys.mjs`: hooks=2 files=2 removed=1 conflicts=0; why the wrap rewrites a line of Mozilla, which conflicts when that line changes, while the line added after the `try` block also runs when `onStartup` fails.

The numbers of the other shape are an estimate: the same two files, with one line of Mozilla rewritten. At a port each line goes back after the end of the wait it reports. It falls if `FirstStartup.init` or `ExperimentAPI` no longer end at those two places.

## Our own files

- `juggler/StealthFirstPage.sys.mjs`: `stealthFirstStartupEnded(state)` and `stealthExperimentManagerStarted()` (the anchors), `stealthBeforeFirstWindow()` and `stealthAfterWindow()` (the waits).
- `juggler/protocol/BrowserHandler.js`: `Browser.newPage` awaits `stealthBeforeFirstWindow()` before `this._targetRegistry.newPage(...)` and `stealthAfterWindow()` after it. No other command changes.
- `juggler/tests/the_reply_to_the_first_newpage_waits_for_the_first_startup_and_for_nimbus.test.mjs`, `juggler/tests/the_end_of_first_startup_is_told_to_juggler_when_init_returns.test.mjs`, `juggler/tests/the_end_of_onstartup_is_told_to_juggler_whether_it_succeeded_or_failed.test.mjs`.
