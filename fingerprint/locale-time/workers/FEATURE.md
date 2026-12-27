# fingerprint/locale-time/workers

Category: other, spoof
Prefs: `stealthfox.language.containers`, `stealthfox.timezone.containers`
Test: wrapper `tests/test_context_locale_e2e.py`, `tests/test_a_change_of_the_language_in_the_persona_file_is_one_languagechange_in_a_window_and_a_dedicated_worker_e2e.py`, `tests/test_a_change_of_the_persona_file_reaches_a_service_worker_and_a_dedicated_worker_e2e.py`, `tests/test_the_zone_follows_the_exit_against_retail_e2e.py`; gtest `StealthContainerTimezone.*`

## What it does

A dedicated, shared or service worker and a worklet speak the language and keep the time of the context that created them, not those of the process: the same `navigator.languages`, Intl locale and zone as the window of that context. The value is the context's own; when the creator carries none it is the entry of the container in the two prefs, then the session's (`intl/locale/StealthSessionPrefs.h`). A worker that declares a language ignores the process-wide `intl.accept_languages` broadcast, as `Navigator::GetLanguages` does in a window. A change of the value reaches a running worker: one `languagechange` for a new list, none for a new zone.

## Hooks in Mozilla files

- `dom/workers/WorkerPrivate.cpp`: the constructor, in the branch with no parent, declares language and zone in the load info, in the body so that the order of construction does not change; `UpdateLanguageOverrideInternal` opens a scope that says `languagechange` once, and hands the realm the primary language tag; `UpdateLanguagesInternal` returns early for a worker that declares a language.
- `dom/workers/RuntimeService.cpp` and `.h`, `dom/workers/moz.build`: each process registers one callback on the two prefs at `Init` and removes it at `Cleanup`, because a service worker is no worker of any window and `BrowsingContext::DidSet` does not reach it. The friend line gives it the list of workers.
- `dom/serviceworkers/ServiceWorkerPrivate.cpp` and `moz.build`: `RefreshRemoteWorkerData` writes into the data of a spawn the language and zone that the pages of the context agree on, because a service worker has no owner document.
- `dom/worklet/WorkletImpl.cpp` and `.h`, `dom/worklet/WorkletGlobalScope.cpp`: the values are read on the main thread when the worklet is created, kept in one member, never changed, and put on the realm options. A worklet would otherwise take the process's zone and a locale that nothing set.
- `dom/base/test/gtest/moz.build`: the gtests.

## Our files

- `dom/workers/StealthWorkerDeclaration.h`: the declaration at birth, the guard of the broadcast, the `languagechange` scope.
- `dom/workers/StealthContainerTimezone.{h,cpp}`: the callback on the two container prefs and the one updater of the running service workers.
- `dom/serviceworkers/StealthServiceWorkerDeclaration.{h,cpp}`: the language and zone of a spawn.
- `dom/worklet/StealthWorkletDeclaration.h`: access to `WorkletLoadInfo` and the realm options. It includes `nsPIDOMWindowInlines.h` itself, or `WorkletImpl.cpp` links only when the unified build groups it with a file that does.

## Tests of the hooks

- Constructor, guard, service worker spawn data, worklet: `test_context_locale_e2e.py`.
- `languagechange` scope and realm tag: the two persona file tests.
- Registration of the callback: `test_the_zone_follows_the_exit_against_retail_e2e.py::test_after_the_change_every_surface_says_the_zone_of_the_new_exit`.

## Limits

- No test turns red without the removal of the callback at `Cleanup`, which only runs at shutdown.
- A service worker spawn also resolves its values from the container prefs, so no test separates the spawn data from that fallback.
- A spawn walks every browsing context group, on the main thread.

## Shape

chosen: hooks=21 files=10 removed=1 conflicts=0; drop the declaration of the service worker and read the container map in its process: hooks=18 files=8 removed=1 conflicts=0; why the value travels with the birth of the worker, while the container map reaches the process on another channel, with no order between the two.

The other shape would remove StealthServiceWorkerDeclaration, its hook in ServiceWorkerPrivate::RefreshRemoteWorkerData and its line of dom/serviceworkers/moz.build.
RemoteWorkerData is sent over PBackground (PRemoteWorkerService), and the map is a preference, updated over PContent.
