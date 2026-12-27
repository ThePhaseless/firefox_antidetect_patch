/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthSessionDeclaration_h
#define mozilla_dom_StealthSessionDeclaration_h

#include "js/TypeDecls.h"
#include "mozilla/Attributes.h"
#include "nsString.h"
#include "nsStringFwd.h"
#include "prtime.h"

class nsAtom;
class nsDocShell;
class nsGlobalWindowInner;

namespace JS {
class RealmOptions;
}

namespace mozilla::dom {

class BrowsingContext;
class Document;

/**
 * STEALTHFOX (firefox-50): the ONE reader of the time zone and the language a
 * page declares, for every realm the engine creates for web content and every
 * value it computes from local time.
 *
 * WHAT IT READS. The TOP BrowsingContext's TimezoneOverride and
 * LanguageOverride fields: synchronised to every process, seeded in the parent
 * from the session's `juggler.timezone.override` / `juggler.locale.override`
 * (BrowsingContext::Attach), and replaced per context when a client sets a
 * context's own zone or language. When the field is empty, or there is no
 * context to ask (a document no window owns), it is the session's declaration
 * (intl/locale/StealthSessionPrefs.h, the one reader of those prefs).
 *
 * WHY ONE READER. Until firefox-50 the window took the field, workers and
 * worklets took the PROCESS's zone (`TZ`, read by ICU), worklets a default
 * locale nobody set, and `document.lastModified` and EXSLT's date the C
 * runtime's local time. On Windows no single `TZ` satisfies both of its
 * readers - the C runtime ignores an IANA name and ICU ignores most POSIX
 * forms - so a page saw the session's zone in Date and the machine's in a
 * Worker ([B334]) or in lastModified ([B339]); and a context with a zone of
 * its own saw the session's in all of those ([B346]). Every one of them now
 * asks here.
 *
 * Empty only when nothing is declared, i.e. the engine was launched without
 * invisible_core: every caller then keeps Firefox's own path, which is the
 * engine not having been told anything, not a fallback from a declaration.
 *
 * Main thread only: a BrowsingContext's fields are read there.
 *
 * BrowsingContext::DidSet(LanguageOverride) reads it too: the field, or the
 * session's declaration when the field is empty, so a context whose override
 * is cleared speaks the session's language, never the build's.
 *
 * BrowsingContext::DidSet(TimezoneOverride) reads it as well: the field, or
 * the session's declaration when the field is empty. It replaces a "lock" that
 * read the pref and preferred it to the field: in a content process the pref
 * arrived empty, so the lock held only in the parent, where no page realm
 * lives, and a context's own zone was overridden by the session's there only.
 * Now the field wins everywhere, as it does for the language, and a cleared
 * field falls to the session's zone in every process, never to the host's.
 */
void GetDeclaredTimezone(BrowsingContext* aContext, nsAString& aZone);
void GetDeclaredLanguage(BrowsingContext* aContext, nsACString& aLanguage);
// Workers carry their owner's fields in WorkerLoadInfoData and fall to the
// session's in WorkerPrivate, through the same intl::OrSession*.

// The two values as BrowsingContext::DidSet reads them: the value of the field
// (`aOverride`, of the top context itself) or, when it is empty, the session's
// declaration. Same result as GetDeclaredLanguage / GetDeclaredTimezone of the
// top BrowsingContext. Main thread only.
nsCString StealthLanguageOrSession(const nsCString& aOverride);
nsString StealthTimezoneOrSession(const nsString& aOverride);

// The same for a document: its BrowsingContext, or the window it is scoped to
// when it has none (a document made by DOMParser or XMLHttpRequest).
void GetDeclaredTimezone(const Document* aDocument, nsAString& aZone);
void GetDeclaredLanguage(const Document* aDocument, nsACString& aLanguage);

/**
 * STEALTHFOX (firefox-50): the declaration of this document's context, or the
 * session's when the context carries none, for the realm that is created for
 * the global of `aDocument`. Same values that GetDeclaredLanguage /
 * GetDeclaredTimezone give for `aDocument->GetBrowsingContext()` - NOT the
 * Document overloads above, which fall back to the scope window's context for
 * a document without one; a document that gets a global of its own has a
 * context of its own, and when it has none the session's values are what the
 * realm has always received. `aDocument` must not be null. Main thread only.
 */
nsCString GetDeclaredRealmLanguage(Document* aDocument);
nsString GetDeclaredRealmTimezone(Document* aDocument);

/**
 * The declared time zone and default Intl locale of a realm the engine creates
 * for web content. Called right AFTER Mozilla's own code for the same options
 * (xpc::InitGlobalObjectOptions for the window and worker realms,
 * WorkletGlobalScope::CreateRealmOptions), which stays as Mozilla wrote it:
 * when resistFingerprinting asks for its spoofed values (aForceUTC,
 * aLocaleEnUS) this does nothing and they stay. Otherwise it sets the declared
 * zone and the PRIMARY TAG of `aLanguage`, which may be an Accept-Language list
 * ("fr-FR, fr", so navigator.languages reports the whole list) where the
 * realm's default locale is a single BCP-47 tag. What it adds to Mozilla's:
 * that tag in the window and worker realms, and both values in a worklet
 * (Mozilla's worklet code sets only the spoofed ones). Any thread: the caller
 * brings the declared values.
 */
void SetDeclaredRealmTimeAndLanguage(JS::RealmOptions& aOptions,
                                     bool aForceUTC, bool aLocaleEnUS,
                                     const nsACString& aLanguage,
                                     const nsAString& aZone);

/**
 * BrowsingContext::Attach: if our `juggler.timezone.override` pref is set and
 * this is a top-level BC with no override yet, seed it from the pref. This
 * guarantees the pref is the single source of truth, even when no caller
 * (Playwright, WebDriver, ...) ever invokes Browser.setTimezoneOverride. The
 * setter triggers DidSet which propagates the value per-realm.
 *
 * Same single-source-of-truth pattern for the locale. The
 * juggler.locale.override pref seeds the LanguageOverride FIELD, whose DidSet
 * applies JS::SetRealmLocaleOverride per-realm - making Intl.DateTimeFormat /
 * NumberFormat / toLocaleString follow the locale. languageOverride (docShell)
 * only covers navigator.language + the Accept-Language header; without this the
 * realm's default Intl locale stays at the build app locale (en-US), a
 * navigator-vs-Intl mismatch flagged for non-US locales.
 *
 * The zone is seeded first, then the language. Main thread only.
 */
void SeedDeclaredTimezoneAndLanguage(BrowsingContext* aContext);

/**
 * Sets the default Intl locale of a window realm from the declared language.
 * The override may be an Accept-Language list ("fr-FR, fr") so that
 * navigator.languages reports the full desktop-default list; the realm's Intl
 * default locale is a single BCP-47 tag, so it takes the list's primary tag.
 * `aLanguage` must not be empty: the caller clears the override with nullptr
 * itself. Main thread only.
 */
void SetRealmDeclaredLocale(JS::Realm* aRealm, const nsACString& aLanguage);

/**
 * JS::SetRealmLocaleOverride for the realm of a window, with the declared
 * language in the form the realm takes: Mozilla's caller (BrowsingContext::
 * DidSet(LanguageOverride)) passes `PromiseFlatCString(languageOverride).get()`
 * as it always did, which may be an Accept-Language list ("fr-FR, fr"); the
 * realm's Intl default locale is a single BCP-47 tag, so it takes the list's
 * primary tag, and the document of the window follows (SetRealmDeclaredLocale).
 * `aLanguage` must not be empty. Main thread only.
 */
void StealthSetRealmLocaleOverride(JS::Realm* aRealm, const char* aLanguage);

/**
 * What Document::GetFormattedTimeString (document.lastModified) and EXSLT's
 * date:date-time() call in place of PR_ExplodeTime, with the parameters Mozilla
 * chose: PR_GMTParameters (resistFingerprinting asks for UTC) is exploded as
 * PR_ExplodeTime does, the declared zone not consulted. PR_LocalTimeParameters
 * is the local time of a page in `aDocument`, with `tm_params` filled: the
 * declared zone's wall clock at that instant (daylight saving included),
 * computed with ICU. It replaces the C runtime's local time, which on Windows
 * is the host's whatever `TZ` says ([B339]); that path remains only when
 * nothing is declared. A zone ICU does not know is exploded as UTC, never as
 * the host's. `aDocument` must not be null. Main thread only.
 */
void StealthExplodeTime(const Document* aDocument, PRTime aTime,
                        PRTimeParamFn aParams, PRExplodedTime* aExploded);

/**
 * Document::GetFormattedTimeString (document.lastModified) is a static function
 * of Mozilla's that has no document. StealthTimeDocumentScope, a local at each
 * of its two callers, says whose time the block formats (the caller's `this`)
 * for as long as the block lives: it notes the document in its constructor and
 * puts back what was noted before in its destructor (so nested blocks nest).
 * The call of Mozilla's PR_ExplodeTime in the function is
 * StealthExplodeTime(aTime, aParams, aExploded), the same arguments, which uses
 * the document noted. Called with none noted (a caller no hook announced), it is
 * PR_ExplodeTime itself, as Mozilla has it. Main thread only.
 */
class MOZ_RAII StealthTimeDocumentScope {
 public:
  explicit StealthTimeDocumentScope(const Document* aDocument);
  ~StealthTimeDocumentScope();
  StealthTimeDocumentScope(const StealthTimeDocumentScope&) = delete;
  StealthTimeDocumentScope& operator=(const StealthTimeDocumentScope&) = delete;

 private:
  const Document* mPrevious;
};

void StealthExplodeTime(PRTime aTime, PRTimeParamFn aParams,
                        PRExplodedTime* aExploded);

/**
 * STEALTHFOX: the language of a document's text that declares none is the
 * language of ITS CONTEXT, not of the process.
 *
 * Document::mLanguageFromCharset is EncodingToLang's answer, which for every
 * encoding without a language of its own (UTF-8 above all) is the process's
 * locale language, the session's. That atom is the language group of the
 * document's text with no `lang`, so a browser launched en-US whose context
 * declares ja-JP chose its CJK and Cyrillic fonts as an en-US one.
 *
 * The atom is a cache that every thread reads (the style threads too), so it
 * stays a cache, refreshed on the main thread where the context is known:
 * when it is computed (a charset change; the constructor, where there is no
 * context yet and the session's language stands), when the document gets its
 * container (Document::SetContainer: the context exists from then), and when
 * the context's language changes while the document lives
 * (SetRealmDeclaredLocale, from BrowsingContext::DidSet(LanguageOverride)).
 *
 * StealthDocumentCharsetLanguage gives, for the atom EncodingToLang answered, the
 * context's language (the top BrowsingContext's LanguageOverride, or the
 * session's) as an atom interned for the life of the process (a Document
 * holds the pointer without owning it) when the encoding has no language of
 * its own; an encoding that has one keeps it, and so does a session that
 * declares nothing. ChooseCharsetLanguage is the decision as a function of
 * three atoms; InternedLanguage turns a declared Accept-Language list into
 * the atom of its primary tag in lower case, null when the list is empty.
 * Main thread only.
 */
nsAtom* ChooseCharsetLanguage(nsAtom* aFromCharset, nsAtom* aProcessLanguage,
                              nsAtom* aDeclared);
nsAtom* InternedLanguage(const nsACString& aDeclared);
nsAtom* StealthDocumentCharsetLanguage(const Document* aDocument,
                                nsAtom* aFromCharset);

// Document::SetContainer, right after it stored the container: the context is
// known now, so the language of the text with no `lang` is computed again.
// Nothing with no container. Main thread only.
void StealthDocumentContainerSet(Document* aDocument, nsDocShell* aContainer);

/**
 * STEALTHFOX: `languagechange`, once, when the languages a page resolves change,
 * as a retail Firefox says it, and never otherwise.
 *
 * The engine seeds the field LanguageOverride of every top BrowsingContext, so
 * the languages of a page come from the field, not from intl.accept_languages.
 * Stock raises the event from the observer of that pref, in every window,
 * whether the languages of the window changed or not: with the field in charge
 * that would be an event in a context whose own list did not change. So:
 *  - StealthPrefLanguageEventIsTheFields: the observer of the pref leaves the
 *    event to the field when the window's top context carries one (`aSkip` is
 *    Mozilla's own reason to leave, passed through);
 *  - StealthAnnounceLanguageChange: BrowsingContext::DidSet(LanguageOverride),
 *    once the realms, the caches and the workers hold the new list, tells every
 *    current window of the tree, once, when the list changed
 *    (intl::StealthLanguageChangeAnnounced). The windows are collected before
 *    the first handler runs: a handler may change the tree.
 * Main thread only.
 */
bool StealthPrefLanguageEventIsTheFields(nsGlobalWindowInner* aWindow,
                                         bool aSkip);
void StealthAnnounceLanguageChange(BrowsingContext* aTop,
                                   const nsCString& aOldOverride,
                                   const nsCString& aNewResolved);

/**
 * STEALTHFOX: the zone and the default Intl locale of a window's realm are
 * moved by BrowsingContext::DidSet(TimezoneOverride) and DidSet(LanguageOverride);
 * a sandbox is not a window's realm, and it takes both once, at its birth
 * (xpc::CreateSandboxObject). The sandboxes of the automation protocol (the
 * world where the client's code runs, page.evaluate and the like) would keep
 * the zone and the language they were born with. Each of the two tells, for
 * every window of the tree that lives in this process, the value DidSet has
 * just resolved (the field, or the session's declaration when it is empty): a
 * notification `stealth-declared-timezone` (the IANA name) or
 * `stealth-declared-language` (the primary tag, as the sandbox is born with
 * it), subject the window's BrowsingContext, data the value (empty: no
 * override). juggler/content/FrameTree.js listens and moves its sandboxes with
 * Cu.setSandboxTimezoneOverride / Cu.setSandboxLocaleOverride, as WebDriver
 * BiDi does for its own. The page sees nothing: the sandboxes are ours, and the
 * notification is sent after the realms of the page have been moved.
 * Main thread only.
 *
 * When the field held a value and `aResolved` is another one, each of the two
 * first moves the windows that a script can still read and the walk of the tree
 * does not reach (a removed or navigated frame, a closed popup): their realm
 * takes the value, and a discarded top takes it in its field.
 */
void StealthAnnounceDeclaredTimezone(BrowsingContext* aTop,
                                     const nsString& aOldValue,
                                     const nsString& aResolved);
void StealthAnnounceDeclaredLanguage(BrowsingContext* aTop,
                                     const nsCString& aOldValue,
                                     const nsCString& aResolved);

// What BrowsingContext::DidSet(LanguageOverride) says once its realms, caches
// and workers hold the new list: StealthAnnounceDeclaredLanguage, then
// StealthAnnounceLanguageChange, in that order, so that the sandboxes of the
// automation have moved when the page hears the event. Main thread only.
void StealthAnnounceLanguageOfTheContext(BrowsingContext* aTop,
                                         const nsCString& aOldValue,
                                         const nsCString& aResolved);

// How many times StealthAnnounceDeclaredTimezone and
// StealthAnnounceDeclaredLanguage have walked those windows (the gtest).
uint32_t StealthKeptWindowWalksForTests();

// Computes the document's language again; when it changed and the document is
// already styled, flushes its font cache and restyles it, as a change of
// charset does (nsPresContext::DocumentCharSetChanged). Main thread only.
void RefreshDocumentLanguage(Document* aDocument);

}  // namespace mozilla::dom

#endif  // mozilla_dom_StealthSessionDeclaration_h
