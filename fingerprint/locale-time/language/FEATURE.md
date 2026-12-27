# fingerprint/locale-time/language

Category: build, other, spoof
Prefs: none read here (the language comes from `juggler.locale.override` through `intl::SessionLanguageTag`, in
`fingerprint/locale-time/session-declaration`)
Test: gtests `Intl_Locale_StealthSystemLocales.*` (intl/locale/tests/gtest), wrapper:tests/test_context_locale_e2e.py,
wrapper:tests/test_a_change_of_the_language_in_the_persona_file_is_one_languagechange_in_a_window_and_a_dedicated_worker_e2e.py

## What it does

The language the session declares is the machine's language for the two questions that have no context to ask: the regional
preferences locales (web-exposed locales, date and time inputs, `AppDateTimeFormat`) and the language of text that declares none (the
font language group of a canvas with no `lang`, `nsFontCache`, `EncodingToLang`). Both read `OSPreferences::GetRegionalPrefsLocales`, so
the value is declared there and the operating system is not asked. Mozilla's own rule stays: the regional language is used only when it
matches the app locale, unless the OS regional preferences are asked for.

The atom of text with no `lang` is one per process. A worker asks first for the language its realm carries (`WorkerLocaleLanguage`), so an
OffscreenCanvas in a worker of a context with its own language draws with that language group; the main thread of a second context keeps
the session's. With nothing declared Firefox's own path runs.

A change of a context's language is one `languagechange` in windows and dedicated workers, as in a retail Firefox.

## Hooks in Mozilla files

Each with what goes red without it.

- `intl/locale/OSPreferences.cpp`: first statement of `GetRegionalPrefsLocales`, the declared tag as the only entry (the include is the one
  of `session-declaration`). Gtests `TheDeclaredLanguageIsTheRegionalLanguage`, `WithTheOSLocalesPreferenceTheDeclaredLanguageIsTheOnlyOne`.
- `intl/locale/nsLanguageAtomService.cpp`: include, and first statement of `GetLocaleLanguage` the worker's own language. Gtest
  `TheLanguageAtomServiceAnswersAWorkersDeclaredLanguage`.
- `docshell/base/BrowsingContext.cpp`: one call at the end of `DidSet(LanguageOverride)`, `StealthAnnounceLanguageOfTheContext` (of
  `session-declaration`), that says the change once to the sandboxes of the automation and then to the windows. The persona file e2e.
- `dom/base/nsGlobalWindowInner.cpp`: include, and the guard that lets Firefox's `intl.accept_languages` event pass only when the context's
  field did not already say it. The persona file e2e (its control with no change of the resolved list).
- `intl/locale/tests/gtest/moz.build`: our gtest.

## Our own files

- `intl/locale/tests/gtest/TestStealthRegionalLocales.cpp`
- `juggler/tests/the_language_event_is_told_once_per_change_by_the_four_hooks_of_the_language.test.mjs`

No copy of Mozilla code.

## Shape

chosen: hooks=7 files=5 removed=1 conflicts=0; two calls at the end of DidSet of the language override: hooks=8 files=5 removed=1 conflicts=0; why one function of ours holds the order of the two announcements, and Mozilla's function gets one line.

The other shape adds a second line to BrowsingContext::DidSet(FieldIndex<IDX_LanguageOverride>) in docshell/base/BrowsingContext.cpp: the
declared language is announced, then the languagechange event, both after the field has changed, so the two belong to one call.
