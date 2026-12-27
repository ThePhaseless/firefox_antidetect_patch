/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthContainerTimezone_h
#define mozilla_dom_StealthContainerTimezone_h

namespace mozilla::dom::workerinternals {

/**
 * STEALTHFOX: the service workers that are alive when the zone of their
 * container changes follow it, in every process.
 *
 * Browser.setTimezoneOverride changes the zone of a context through the
 * TimezoneOverride field of its pages, whose DidSet updates the realms of the
 * windows and their dedicated and shared workers
 * (BrowsingContext::DidSet(TimezoneOverride)); a service worker is no worker of
 * any window, so it was left with the zone it was born with. Juggler writes the
 * zones of the containers as `stealthfox.timezone.containers`
 * (intl/locale/StealthSessionPrefs.h), a static pref every process has, and the
 * callback registered here, in the RuntimeService of each process, finds the
 * containers whose zone changed and updates the service workers of those
 * containers (WorkerPrivate::UpdateTimezoneOverride, as for the dedicated
 * workers of a window): the zone of the container's entry, or the session's
 * when the entry is gone.
 *
 * The languages follow the same way, from the same registration. A service
 * worker is no worker of any window either, so BrowsingContext::DidSet(
 * LanguageOverride) never reached it, and the field does not reach its
 * process; the intl.accept_languages broadcast (WorkerPrivate::UpdateLanguages)
 * it ignores, as every worker that declares a language does. Juggler writes the
 * languages of the containers as `stealthfox.language.containers`, and the
 * callback registered here finds the containers whose entry changed and calls
 * WorkerPrivate::UpdateLanguageOverride on their service workers, with the
 * entry's list or the session's when the entry is gone: the list they read and
 * the one `languagechange` they say come out of the same path as a dedicated
 * worker's. Like a window's, a container with no entry follows nothing: the
 * session's language is its floor at birth, not a live source.
 *
 * Main thread only. RuntimeService::Init registers, RuntimeService::Cleanup
 * unregisters; both may be called more than once.
 */
void StealthRegisterContainerTimezone();
void StealthUnregisterContainerTimezone();

}  // namespace mozilla::dom::workerinternals

#endif  // mozilla_dom_StealthContainerTimezone_h
