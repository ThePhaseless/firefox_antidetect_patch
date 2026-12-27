/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_intl_StealthSessionPrefs_h__
#define mozilla_intl_StealthSessionPrefs_h__

#include <stdint.h>

#include "mozilla/AlreadyAddRefed.h"
#include "nsError.h"
#include "nsStringFwd.h"
#include "nsTArrayForwardDeclare.h"

class nsAtom;

namespace mozilla::intl {

/**
 * STEALTHFOX (firefox-50): the time zone and the language the SESSION
 * declares, and the only code that reads them.
 *
 * invisible_core writes them as `juggler.timezone.override` (an IANA zone) and
 * `juggler.locale.override` (an Accept-Language list, "it-IT, it, en-US, en"),
 * static prefs that reach every process and any thread (StealthPrefList.yaml).
 *
 * A context may carry its own zone and language, in its top BrowsingContext's
 * TimezoneOverride and LanguageOverride fields; the session's are the floor
 * under them (dom/base/StealthSessionDeclaration.h), and the answer to the
 * process-wide questions that have no context to ask: the regional settings
 * of the machine (LocaleService::GetRegionalPrefsLocales, which still weighs
 * them against the app locale as upstream does) and the fallback language of
 * text without `lang` (nsLanguageAtomService::GetLocaleLanguage). Both asked
 * the host's OSPreferences, so a page measured the machine.
 *
 * Empty only when nothing is declared, i.e. the engine was launched without
 * the core: every caller then keeps Firefox's own path.
 *
 * Any thread.
 */

// A context's own declaration when it carries one, the session's otherwise:
// the argument holds the context's value on entry (a top BrowsingContext's
// field, or the copy a worker carried from it) and the declared one on exit.
void OrSessionLanguage(nsACString& aLanguage);
void OrSessionTimezone(nsAString& aZone);

// STEALTHFOX: the zone of a CONTAINER (a userContextId), between the context's
// own and the session's. Juggler writes the zones the contexts declare as the
// pref `stealthfox.timezone.containers`: `<userContextId>=<IANA zone>` entries
// separated by `;` ("7=Asia/Tokyo;17=America/Phoenix"), in the order of the
// ids. A reading that has no field of its own to ask (a worker born while no
// page of its container is open, a popup's first realm) declares its
// container's zone, never the session's: the session's is the floor under it.
//
// ContainerTimezone is the function of a string: true, with the zone, when the
// map has an entry for exactly that id ("1" is not "12"; the first entry of an
// id wins), false and aZone untouched otherwise. A malformed entry (no "=", an
// id that is not a decimal number or does not fit, an empty zone) is skipped.
bool ContainerTimezone(const nsACString& aMap, uint32_t aUserContextId,
                       nsAString& aZone);
// The ids whose entry differs between two maps (present in one only, or with
// another zone), each once, in the order of first appearance.
void ContainerTimezoneChanges(const nsACString& aBefore,
                              const nsACString& aAfter,
                              nsTArray<uint32_t>& aChanged);
// As OrSessionTimezone, with the container's entry first: aZone is kept when
// it holds a value, else the pref's entry for aUserContextId, else the
// session's.
void OrContainerTimezone(uint32_t aUserContextId, nsAString& aZone);

// STEALTHFOX: the language of a CONTAINER, as the zone above. Juggler writes
// the languages the contexts declare as the pref `stealthfox.language.containers`:
// `<userContextId>=<Accept-Language list>` entries separated by `|`
// ("7=ja-JP, ja|17=de-DE, de;q=0.9"), in the order of the ids, one entry per
// live context with a language of its own. The pref is the one channel that
// reaches every content process: the field of a BrowsingContext reaches only
// the processes that hold the context, and a service worker is in another.
//
// ContainerLanguage: true, with the list, when the map has an entry for exactly
// that id (the first entry of an id wins), false and aLanguage untouched
// otherwise; a malformed entry (no "=", an id that is not a decimal number or
// does not fit, an empty list) is skipped. ContainerLanguageChanges: the ids
// whose entry differs between two maps (present in one only, or with another
// list), each once, in the order of first appearance.
// OrContainerLanguage: aLanguage is kept when it holds a value, else the pref's
// entry for aUserContextId, else the session's.
bool ContainerLanguage(const nsACString& aMap, uint32_t aUserContextId,
                       nsACString& aLanguage);
void ContainerLanguageChanges(const nsACString& aBefore,
                              const nsACString& aAfter,
                              nsTArray<uint32_t>& aChanged);
void OrContainerLanguage(uint32_t aUserContextId, nsACString& aLanguage);

// The session's language as one tag, or empty.
void SessionLanguageTag(nsACString& aTag);

// The head of OSPreferences::GetRegionalPrefsLocales: when a language is
// declared, aRetVal is that language as the only entry and the answer is true,
// so the operating system is not asked; else false with aRetVal as it was.
bool StealthDeclaredRegionalPrefsLocales(nsTArray<nsCString>& aRetVal);

// STEALTHFOX: whether a change from one Accept-Language list to another is a
// change a page must hear about with `languagechange`. A retail Firefox says it
// once per change of the languages it resolves (nsGlobalWindowInner::Observe,
// WorkerPrivate::UpdateLanguagesInternal), never for a list that resolves to the
// same languages: the lists are compared as Navigator::GetAcceptLanguages
// resolves them, tag by tag, in order, ignoring spaces, q-values, "_" against
// "-" and the case ("it-it, it" is "it-IT,it;q=0.9"). An old list that is empty
// is the seed of a context that has just been born (BrowsingContext::Attach):
// nobody listens yet and nothing changed, so no. A pure function of its two
// strings; any thread.
bool StealthLanguageChangeAnnounced(const nsACString& aOld,
                                    const nsACString& aNew);

// The primary tag of an Accept-Language list: "fr-FR, fr, en-US, en" gives
// "fr-FR"; a single tag passes through. The one place the list becomes a tag,
// for every realm and every process-wide question that needs a BCP-47 tag.
// A realm takes only this tag; navigator.languages keeps the full list.
void PrimaryLanguageTag(const nsACString& aList, nsACString& aTag);
// PrimaryLanguageTag as a value, for a hook that wraps an expression (a realm's
// locale override in CreateSandboxObject): the tag of the list, a string that
// lives to the end of the full expression it is called in.
nsCString StealthPrimaryLanguageTag(const nsACString& aList);

// STEALTHFOX: the languages "the machine" has, as the session declares them,
// in place of this machine's. `OSPreferences::GetSystemLocales` asked the
// operating system (Windows: the user's language list; Linux: setlocale), and
// everything built on it read the host: the order of the CJK fallback fonts
// (gfxPlatformFontList::FontPrefs), the negotiation of the app locale. The
// declared Accept-Language list ("it-IT, it, en-US, en") becomes the list a
// machine has: the tags in order, without a bare language that a regional
// tag of the same language already stands for ("it" next to "it-IT"), without
// q-values, without repeats.
//
// SystemLocalesFromDeclared is the function of a string (nothing declared
// gives false and leaves aLocales empty: the caller keeps Mozilla's own path).
// SessionSystemLocales reads the session's declaration.
bool SystemLocalesFromDeclared(const nsACString& aDeclared,
                               nsTArray<nsCString>& aLocales);
//
// WHY THE DECLARATION IS READ WHEN THE LOCALES ARE ASKED, NOT WHERE THE HOST IS
// READ. User preferences (the profile's user.js, which carries
// juggler.locale.override) are applied after the first requests XPCOM startup
// can make, and OSPreferences caches what it reads for good. The one caller
// that can ask before the declaration is readable is the negotiation of the
// application's own locale: LocaleService::ReadRequestedLocales
// (intl/locale/LocaleService.cpp:101 and :119), which falls back to the
// operating system's locales when intl.locale.requested is empty, and the core
// declares that pref, so the declared one wins when it is there. What that
// negotiation decides is the language of the browser's own interface, which a
// page cannot read; everything a page can reach (the CJK order of
// gfxPlatformFontList::FontPrefs, gfxDWriteFontList.cpp:304 and :1295, the
// locales ContentParent.cpp:2720 hands to content processes) asks later, and
// asks here.
bool SessionSystemLocales(nsTArray<nsCString>& aLocales);
// The first of them, as a single tag; false when nothing is declared.
bool SessionSystemLocale(nsACString& aLocale);

// STEALTHFOX: the language of a WORKER thread's text is its context's.
//
// nsLanguageAtomService::GetLocaleLanguage is the language of text that
// declares none, and it is one atom for the process: a canvas of a worker has
// no document to ask, so an OffscreenCanvas in a worker of a context that
// declares ja-JP, in a browser launched en-US, drew with the session's
// language. A worker declares its own at its birth, on its own thread, when
// its realm is created (SetDeclaredRealmTimeAndLanguage): the tag is kept for
// the thread. WorkerLocaleLanguage is null on every thread that is not a
// worker with a declaration (the main thread above all), where the process's
// answer stands. The atom is interned for the life of the process, so it is
// valid on any thread.
// An empty list clears the thread's language.
void SetWorkerLocaleLanguage(const nsACString& aDeclared);
nsAtom* WorkerLocaleLanguage();

}  // namespace mozilla::intl

#endif  // mozilla_intl_StealthSessionPrefs_h__
