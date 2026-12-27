# fingerprint/locale-time/session-declaration

Category: build
Prefs: juggler.locale.override, juggler.timezone.override, stealthfox.language.containers, stealthfox.timezone.containers
(read by our functions, not by a hook line)
Test: gtest:Intl_Locale_StealthSystemLocales.* (intl/locale/tests/gtest; with nothing declared Mozilla's path answers),
gtest:StealthDocumentLanguage.* (dom/base/test/gtest), wrapper:tests/test_context_locale_e2e.py

## What it does

This folder reads what the session and each context declare: the language and the time zone. The languages of the machine
(`OSPreferences::GetSystemLocales`, `GetSystemLocale`) are the declared list, never the operating system's: tags in order, without
q-values, repeats or a bare language a regional tag already stands for. A window resolves its zone as field, opener, container,
session, and its language as field, session; a worker as owner, container, session. With nothing declared Mozilla's own path answers.

The values are read when the locales are asked, not where the host is read: user preferences, which carry the declaration, are applied
after the first requests XPCOM startup can make, and `OSPreferences` caches what it reads. The one earlier caller is the language of the
browser's own interface, which a page cannot read.

## Hooks in Mozilla files

Each with what goes red without it.

- `intl/locale/OSPreferences.cpp`: include, and the first statement of `GetSystemLocales` and of `GetSystemLocale`. Gtest
  `TheDeclaredListIsWhatEveryCallerOfTheSystemSees`.
- `dom/base/nsGlobalWindowOuter.cpp`: include, and `SetNewDocument` creates the realm's global with the declared language and zone in place
  of Mozilla's two arguments. `test_intl_in_the_page_realm_follows_the_language_and_zone_*` in test_context_locale_e2e.py.
- `dom/base/moz.build`, `intl/locale/moz.build`, the two gtest `moz.build`: our files.

## Our own files

- `dom/base/StealthSessionDeclaration.{h,cpp}`
- `intl/locale/StealthSessionPrefs.{h,cpp}`
- `dom/base/test/gtest/TestStealthDocumentLanguage.cpp`
- `intl/locale/tests/gtest/TestStealthSystemLocales.cpp`

No copy of Mozilla code.

## Shape

chosen: hooks=11 files=6 removed=2 conflicts=0; fill the language and time zone fields in the content process too: hooks=9 files=5 removed=0 conflicts=0; why it is not shown that the content fill happens before the first global of a popup, where the page reads the language.

The other shape would run SeedDeclaredTimezoneAndLanguage outside the parent process as well, and leave CreateNativeGlobalForInner (dom/base/nsGlobalWindowOuter.cpp) as Mozilla has it.
A BrowsingContext made by window.open() is born in the content process, and its first global is created there.
