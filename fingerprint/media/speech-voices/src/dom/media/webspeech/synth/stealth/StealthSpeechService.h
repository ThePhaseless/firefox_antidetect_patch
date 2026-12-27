/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_WEBSPEECH_SYNTH_STEALTH_STEALTHSPEECHSERVICE_H_
#define DOM_MEDIA_WEBSPEECH_SYNTH_STEALTH_STEALTHSPEECHSERVICE_H_

#include "nsCOMPtr.h"
#include "nsIObserver.h"
#include "nsISpeechService.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla::dom {

// One voice of the declared list zoom.stealth.voices.list, an entry
// "NAME|LANG|D|L" (D = default 0|1, L = local 0|1).
struct StealthDeclaredVoice {
  nsString mName;
  nsString mLang;
  bool mDefault = false;
  bool mLocal = false;

  // The voiceURI a retail Windows Firefox reports for a voice of SAPI:
  // "urn:moz-tts:sapi:" + name + "?" + lang (SapiService.cpp RegisterVoices).
  void GetUri(nsAString& aUri) const;
  bool operator==(const StealthDeclaredVoice& aOther) const;
};

// The declared list as voices: entries separated by commas, trimmed; an empty
// entry, or one that is not four fields with a name and a language, is
// skipped, and so is a voice whose URI an earlier one has taken (the registry
// refuses a second voice with the same URI).
void StealthParseDeclaredVoices(const nsACString& aList,
                                nsTArray<StealthDeclaredVoice>& aVoices);

// Whether a list is declared: the pref holds anything at all. With no list the
// engine is stock Firefox: the registry and the services of the host are born
// at the first use of the synthesis, as in the retail, and not at launch.
bool StealthListIsDeclared(const nsACString& aList);

// How many voices at the start of the two lists are the same voice in the same
// place: the voices of the old list from there on are removed, those of the
// new list from there on are added.
uint32_t StealthCommonPrefix(const nsTArray<StealthDeclaredVoice>& aOld,
                             const nsTArray<StealthDeclaredVoice>& aNew);

// The voice of the host that speaks for a declared voice of language aLang:
// the first with the same tag, else the first with the same primary subtag
// (the part before the first '-'), else the first. -1 for no voice.
int32_t StealthPickHostVoice(const nsAString& aLang,
                             const nsTArray<nsString>& aHostLangs);

// The voice registry's two entrances for the services of the host (SAPI,
// speech-dispatcher, ...), the first statement of nsSynthVoiceRegistry::AddVoice
// and ::NotifyVoicesChanged. Both are false outside the main process.
//
// While a list is declared, a voice a service of the host adds does not go into
// the registry: it goes into a table of ours, in the main process, that no page
// reads, and StealthSpeechService::Speak speaks with it. True: "taken, return
// NS_OK".
bool StealthDivertHostVoice(nsISpeechService* aService, const nsAString& aUri,
                            const nsAString& aName, const nsAString& aLang,
                            bool aLocalService, bool aQueuesUtterances);

// While a list is declared, a `voices changed` of a service of the host (one
// that is not the notice of our own service) is no notice: the list of the
// pages did not change.
bool StealthHostNotifySuppressed();

// The voices of the declared list, in the registry of the main process, as the
// voices of SAPI: the registry of Mozilla says `voiceschanged` for them.
class StealthSpeechService final : public nsISpeechService,
                                   public nsIObserver {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSISPEECHSERVICE
  NS_DECL_NSIOBSERVER

  static already_AddRefed<StealthSpeechService> GetInstanceForService();

  // Make the registry hold the voices of aNewList instead of those it holds
  // now: RemoveVoice for the old ones after the common prefix, AddVoice (and
  // SetDefaultVoice) for the new ones, and one NotifyVoicesChanged if anything
  // changed. Public for the gtest.
  void ApplyList(const nsACString& aNewList);

  // Forget the voices of the host's services (the table Speak picks from). For
  // the gtest, which shares one process and one table between its tests.
  static void ForgetHostVoicesForTest();

 private:
  StealthSpeechService() = default;
  ~StealthSpeechService();

  void Init();
  static void OnListChanged(const char* aPref, void* aClosure);

  nsTArray<StealthDeclaredVoice> mCurrent;
  bool mInitialized = false;
};

}  // namespace mozilla::dom

#endif  // DOM_MEDIA_WEBSPEECH_SYNTH_STEALTH_STEALTHSPEECHSERVICE_H_
