/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/dom/StealthSpeechService.h"

#include "MainThreadUtils.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/nsSynthVoiceRegistry.h"
#include "nsCharSeparatedTokenizer.h"
#include "nsDependentSubstring.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "nsXULAppAPI.h"

namespace mozilla::dom {

namespace {

constexpr auto kListPref = "zoom.stealth.voices.list"_ns;

// A voice a service of the host (SAPI, speech-dispatcher, ...) added while a
// list was declared: the service that has it and the URI it knows it by.
struct HostVoice {
  nsCOMPtr<nsISpeechService> mService;
  nsString mUri;
  nsString mLang;
};

// Main thread only.
StaticAutoPtr<nsTArray<HostVoice>> sHostVoices;
StaticRefPtr<StealthSpeechService> sSingleton;
bool sInOwnNotify = false;

// Raised for the one call of our own notice, and down again on every way out.
class OwnNotifyScope {
 public:
  OwnNotifyScope() {
    MOZ_ASSERT(NS_IsMainThread());
    sInOwnNotify = true;
  }
  ~OwnNotifyScope() { sInOwnNotify = false; }
};

bool IsListDeclared() {
  nsAutoCString list;
  return NS_SUCCEEDED(
             Preferences::GetCString(kListPref.get(), list)) &&
         StealthListIsDeclared(list);
}

}  // namespace

void StealthDeclaredVoice::GetUri(nsAString& aUri) const {
  aUri.AssignLiteral(u"urn:moz-tts:sapi:");
  aUri.Append(mName);
  aUri.AppendLiteral(u"?");
  aUri.Append(mLang);
}

bool StealthDeclaredVoice::operator==(
    const StealthDeclaredVoice& aOther) const {
  return mName.Equals(aOther.mName) && mLang.Equals(aOther.mLang) &&
         mDefault == aOther.mDefault && mLocal == aOther.mLocal;
}

bool StealthListIsDeclared(const nsACString& aList) {
  return !aList.IsEmpty();
}

void StealthParseDeclaredVoices(const nsACString& aList,
                                nsTArray<StealthDeclaredVoice>& aVoices) {
  aVoices.Clear();
  nsTArray<nsString> uris;
  const int32_t length = static_cast<int32_t>(aList.Length());
  int32_t start = 0;
  while (start < length) {
    int32_t comma = aList.FindChar(',', start);
    if (comma < 0) {
      comma = length;
    }
    nsAutoCString entry(Substring(aList, start, comma - start));
    entry.Trim(" \t\r\n");
    start = comma + 1;
    if (entry.IsEmpty()) {
      continue;
    }
    nsTArray<nsCString> fields;
    for (const nsDependentCSubstring& field : entry.Split('|')) {
      fields.AppendElement(field);
    }
    if (fields.Length() != 4 || fields[0].IsEmpty() || fields[1].IsEmpty()) {
      continue;
    }
    StealthDeclaredVoice voice;
    CopyUTF8toUTF16(fields[0], voice.mName);
    CopyUTF8toUTF16(fields[1], voice.mLang);
    voice.mDefault = fields[2].EqualsLiteral("1");
    voice.mLocal = fields[3].EqualsLiteral("1");
    nsAutoString uri;
    voice.GetUri(uri);
    if (uris.Contains(uri)) {
      continue;
    }
    uris.AppendElement(uri);
    aVoices.AppendElement(std::move(voice));
  }
}

uint32_t StealthCommonPrefix(const nsTArray<StealthDeclaredVoice>& aOld,
                             const nsTArray<StealthDeclaredVoice>& aNew) {
  uint32_t common = 0;
  while (common < aOld.Length() && common < aNew.Length() &&
         aOld[common] == aNew[common]) {
    common++;
  }
  return common;
}

static nsDependentSubstring PrimarySubtag(const nsAString& aLang) {
  int32_t dash = aLang.FindChar(u'-');
  return Substring(aLang, 0, dash < 0 ? aLang.Length() : dash);
}

int32_t StealthPickHostVoice(const nsAString& aLang,
                             const nsTArray<nsString>& aHostLangs) {
  if (aHostLangs.IsEmpty()) {
    return -1;
  }
  for (uint32_t i = 0; i < aHostLangs.Length(); i++) {
    if (aHostLangs[i].Equals(aLang)) {
      return static_cast<int32_t>(i);
    }
  }
  if (!aLang.IsEmpty()) {
    for (uint32_t i = 0; i < aHostLangs.Length(); i++) {
      if (PrimarySubtag(aHostLangs[i]).Equals(PrimarySubtag(aLang))) {
        return static_cast<int32_t>(i);
      }
    }
  }
  return 0;
}

bool StealthDivertHostVoice(nsISpeechService* aService, const nsAString& aUri,
                            const nsAString& aName, const nsAString& aLang,
                            bool aLocalService, bool aQueuesUtterances) {
  if (!XRE_IsParentProcess() || !IsListDeclared()) {
    return false;
  }
  MOZ_ASSERT(NS_IsMainThread());
  if (sSingleton &&
      aService == static_cast<nsISpeechService*>(sSingleton.get())) {
    return false;
  }
  if (!sHostVoices) {
    sHostVoices = new nsTArray<HostVoice>();
    ClearOnShutdown(&sHostVoices);
  }
  sHostVoices->RemoveElementsBy([&](const HostVoice& aVoice) {
    return aVoice.mUri.Equals(aUri) && aVoice.mService == aService;
  });
  HostVoice* voice = sHostVoices->AppendElement();
  voice->mService = aService;
  voice->mUri = aUri;
  voice->mLang = aLang;
  return true;
}

bool StealthHostNotifySuppressed() {
  return XRE_IsParentProcess() && !sInOwnNotify && IsListDeclared();
}

NS_IMPL_ISUPPORTS(StealthSpeechService, nsISpeechService, nsIObserver)

already_AddRefed<StealthSpeechService>
StealthSpeechService::GetInstanceForService() {
  MOZ_ASSERT(XRE_IsParentProcess());
  if (!sSingleton) {
    sSingleton = new StealthSpeechService();
    ClearOnShutdown(&sSingleton);
  }
  return do_AddRef(sSingleton);
}

void StealthSpeechService::ForgetHostVoicesForTest() {
  if (sHostVoices) {
    sHostVoices->Clear();
  }
}

StealthSpeechService::~StealthSpeechService() {
  if (mInitialized) {
    Preferences::UnregisterCallback(OnListChanged, kListPref, this);
  }
}

void StealthSpeechService::OnListChanged(const char*, void* aClosure) {
  nsAutoCString list;
  Preferences::GetCString(kListPref.get(), list);
  static_cast<StealthSpeechService*>(aClosure)->ApplyList(list);
}

void StealthSpeechService::Init() {
  MOZ_ASSERT(NS_IsMainThread());
  if (mInitialized) {
    return;
  }
  mInitialized = true;
  Preferences::RegisterCallback(OnListChanged, kListPref, this);
  nsAutoCString list;
  Preferences::GetCString(kListPref.get(), list);
  ApplyList(list);
}

void StealthSpeechService::ApplyList(const nsACString& aNewList) {
  MOZ_ASSERT(NS_IsMainThread());
  nsTArray<StealthDeclaredVoice> next;
  StealthParseDeclaredVoices(aNewList, next);
  const uint32_t common = StealthCommonPrefix(mCurrent, next);
  if (common == mCurrent.Length() && common == next.Length()) {
    return;
  }

  RefPtr<nsSynthVoiceRegistry> registry = nsSynthVoiceRegistry::GetInstance();
  for (uint32_t i = mCurrent.Length(); i > common;) {
    --i;
    nsAutoString uri;
    mCurrent[i].GetUri(uri);
    registry->RemoveVoice(this, uri);
  }
  for (uint32_t i = common; i < next.Length(); ++i) {
    nsAutoString uri;
    next[i].GetUri(uri);
    // One utterance at a time, as SAPI says (SapiService.cpp RegisterVoices).
    registry->AddVoice(this, uri, next[i].mName, next[i].mLang, next[i].mLocal,
                       true);
    if (next[i].mDefault) {
      registry->SetDefaultVoice(uri, true);
    }
  }
  mCurrent = std::move(next);

  // One `voices changed` for the whole change: the notice of our own service.
  OwnNotifyScope own;
  registry->NotifyVoicesChanged();
}

// nsISpeechService

NS_IMETHODIMP
StealthSpeechService::Speak(const nsAString& aText, const nsAString& aUri,
                            float aVolume, float aRate, float aPitch,
                            nsISpeechTask* aTask) {
  if (!sHostVoices || sHostVoices->IsEmpty()) {
    return NS_ERROR_FAILURE;
  }
  nsAutoString lang;
  for (const StealthDeclaredVoice& declared : mCurrent) {
    nsAutoString uri;
    declared.GetUri(uri);
    if (uri.Equals(aUri)) {
      lang = declared.mLang;
      break;
    }
  }
  nsTArray<nsString> hostLangs;
  for (const HostVoice& voice : *sHostVoices) {
    hostLangs.AppendElement(voice.mLang);
  }
  const int32_t index = StealthPickHostVoice(lang, hostLangs);
  if (index < 0) {
    return NS_ERROR_FAILURE;
  }
  nsCOMPtr<nsISpeechService> host = sHostVoices->ElementAt(index).mService;
  const nsString hostUri = sHostVoices->ElementAt(index).mUri;
  return host->Speak(aText, hostUri, aVolume, aRate, aPitch, aTask);
}

// nsIObserver

NS_IMETHODIMP
StealthSpeechService::Observe(nsISupports* aSubject, const char* aTopic,
                              const char16_t* aData) {
  MOZ_ASSERT(NS_IsMainThread());
  if (!strcmp(aTopic, "profile-after-change")) {
    // The registry of the main process is born now, with the voices in it: a
    // content process finds a main process that already holds them. Only when
    // a list is declared: with none the engine is stock Firefox, the registry
    // and the services of the host are born at the first use, as in the retail.
    nsAutoCString list;
    Preferences::GetCString(kListPref.get(), list);
    if (StealthListIsDeclared(list)) {
      RefPtr<nsSynthVoiceRegistry> registry =
          nsSynthVoiceRegistry::GetInstance();
      Init();
    }
  } else if (!strcmp(aTopic, "speech-synth-started")) {
    Init();
  }
  return NS_OK;
}

}  // namespace mozilla::dom
