/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared voices (fingerprint/media/speech-voices): the list is the pref
// zoom.stealth.voices.list, and the main process holds it in the voice registry
// of Mozilla, as the voices of SAPI, through StealthSpeechService. These tests
// run in the main process on the registry itself (no browser, no page): the
// observer service says `synth-voices-changed` for what the registry says, the
// same notice the content processes receive.

#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/dom/StealthSpeechService.h"
#include "mozilla/dom/nsSynthVoiceRegistry.h"
#include "mozilla/gtest/MozAssertions.h"
#include "nsCOMPtr.h"
#include "nsICategoryManager.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsISimpleEnumerator.h"
#include "nsISpeechService.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsTArray.h"

// In the namespace itself, not by using-directives: this file shares a unified
// translation unit with others that have their own.
namespace mozilla::dom {

namespace {

constexpr const char* kPref = "zoom.stealth.voices.list";

// The declared list, as Juggler writes it, put back at the end of a test. The
// registry of the main process is born once, with whatever list is declared at
// that moment: every test declares a list BEFORE it touches the registry, so
// the voices of the host's own services (SAPI on Windows) go to the table of
// ours and never into the registry the tests count.
struct DeclaredVoicesPref {
  explicit DeclaredVoicesPref(const char* aList) { Set(aList); }
  ~DeclaredVoicesPref() { Preferences::ClearUser(kPref); }
  void Set(const char* aList) { Preferences::SetCString(kPref, aList); }
};

class NoticeCounter final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIOBSERVER

  NoticeCounter() {
    nsCOMPtr<nsIObserverService> obs = services::GetObserverService();
    obs->AddObserver(this, "synth-voices-changed", false);
  }
  void Stop() {
    nsCOMPtr<nsIObserverService> obs = services::GetObserverService();
    obs->RemoveObserver(this, "synth-voices-changed");
  }
  uint32_t mCount = 0;
  bool mHadSubjectOrData = false;

 private:
  ~NoticeCounter() = default;
};

NS_IMPL_ISUPPORTS(NoticeCounter, nsIObserver)

NS_IMETHODIMP
NoticeCounter::Observe(nsISupports* aSubject, const char* aTopic,
                       const char16_t* aData) {
  mCount++;
  mHadSubjectOrData = mHadSubjectOrData || aSubject || aData;
  return NS_OK;
}

// A service of the host: it only remembers what it was asked.
class FakeHostService final : public nsISpeechService {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSISPEECHSERVICE

  uint32_t mSpeaks = 0;
  nsString mUri;
  nsISpeechTask* mTask = nullptr;

 private:
  ~FakeHostService() = default;
};

NS_IMPL_ISUPPORTS(FakeHostService, nsISpeechService)

NS_IMETHODIMP
FakeHostService::Speak(const nsAString& aText, const nsAString& aUri,
                       float aVolume, float aRate, float aPitch,
                       nsISpeechTask* aTask) {
  mSpeaks++;
  mUri = aUri;
  mTask = aTask;
  return NS_OK;
}

// The voices the registry holds, in its order: URI, name, lang.
struct RegistryVoice {
  nsString mUri, mName, mLang;
  bool mLocal, mDefault;
};

nsTArray<RegistryVoice> RegistryVoices(nsSynthVoiceRegistry* aRegistry) {
  nsTArray<RegistryVoice> voices;
  uint32_t count = 0;
  EXPECT_NS_SUCCEEDED(aRegistry->GetVoiceCount(&count));
  for (uint32_t i = 0; i < count; i++) {
    RegistryVoice voice;
    EXPECT_NS_SUCCEEDED(aRegistry->GetVoice(i, voice.mUri));
    EXPECT_NS_SUCCEEDED(aRegistry->GetVoiceName(voice.mUri, voice.mName));
    EXPECT_NS_SUCCEEDED(aRegistry->GetVoiceLang(voice.mUri, voice.mLang));
    EXPECT_NS_SUCCEEDED(aRegistry->IsLocalVoice(voice.mUri, &voice.mLocal));
    EXPECT_NS_SUCCEEDED(aRegistry->IsDefaultVoice(voice.mUri, &voice.mDefault));
    voices.AppendElement(std::move(voice));
  }
  return voices;
}

}  // namespace

// The parser of the pref.

TEST(StealthSpeechVoices, TheParserTakesEntriesTrimmedAndSkipsWhatIsNotAVoice)
{
  nsTArray<StealthDeclaredVoice> voices;
  StealthParseDeclaredVoices(
      " Microsoft Zira|en-US|0|1 ,,Microsoft David|en-US|1|1,bad|en-US|0,"
      "|en-US|0|1,Microsoft Zira|en-US|1|1,Microsoft Hedda|de-DE|0|0"_ns,
      voices);
  // The empty entry, the one with three fields, the one with no name and the
  // second voice with the URI of the first are skipped.
  ASSERT_EQ(voices.Length(), 3u);
  EXPECT_TRUE(voices[0].mName.EqualsLiteral("Microsoft Zira"));
  EXPECT_TRUE(voices[0].mLang.EqualsLiteral("en-US"));
  EXPECT_FALSE(voices[0].mDefault);
  EXPECT_TRUE(voices[0].mLocal);
  EXPECT_TRUE(voices[1].mDefault);
  EXPECT_TRUE(voices[2].mName.EqualsLiteral("Microsoft Hedda"));
  EXPECT_FALSE(voices[2].mLocal);

  nsAutoString uri;
  voices[0].GetUri(uri);
  EXPECT_TRUE(uri.EqualsLiteral("urn:moz-tts:sapi:Microsoft Zira?en-US"));

  StealthParseDeclaredVoices(""_ns, voices);
  EXPECT_EQ(voices.Length(), 0u);
}

// The difference between two lists.

TEST(StealthSpeechVoices, TheCommonPrefixIsWhatStaysAndTheRestIsRemovedAndAdded)
{
  nsTArray<StealthDeclaredVoice> a, b;
  StealthParseDeclaredVoices("A|en-US|0|1,B|it-IT|0|1,C|de-DE|0|1"_ns, a);

  StealthParseDeclaredVoices("A|en-US|0|1,B|it-IT|0|1,C|de-DE|0|1"_ns, b);
  EXPECT_EQ(StealthCommonPrefix(a, b), 3u);  // the same list: nothing changes

  StealthParseDeclaredVoices("A|en-US|0|1,X|fr-FR|0|1,B|it-IT|0|1,C|de-DE|0|1"_ns,
                             b);
  EXPECT_EQ(StealthCommonPrefix(a, b), 1u);  // an insertion in the middle

  StealthParseDeclaredVoices("A|en-US|0|1,B|it-IT|0|1"_ns, b);
  EXPECT_EQ(StealthCommonPrefix(a, b), 2u);  // a voice less at the end

  StealthParseDeclaredVoices("A|en-US|1|1,B|it-IT|0|1,C|de-DE|0|1"_ns, b);
  EXPECT_EQ(StealthCommonPrefix(a, b), 0u);  // another field is another voice

  StealthParseDeclaredVoices(""_ns, b);
  EXPECT_EQ(StealthCommonPrefix(a, b), 0u);
}

// The voice of the host that speaks.

TEST(StealthSpeechVoices, TheHostVoiceIsTheSameTagThenTheSamePrimarySubtagThenTheFirst)
{
  nsTArray<nsString> host;
  EXPECT_EQ(StealthPickHostVoice(u"en-US"_ns, host), -1);  // no voice: no pick

  host.AppendElement(u"de-DE"_ns);
  host.AppendElement(u"en-GB"_ns);
  host.AppendElement(u"en-US"_ns);
  host.AppendElement(u"it-IT"_ns);
  EXPECT_EQ(StealthPickHostVoice(u"en-US"_ns, host), 2);  // same tag
  EXPECT_EQ(StealthPickHostVoice(u"en-AU"_ns, host), 1);  // same primary subtag
  EXPECT_EQ(StealthPickHostVoice(u"it"_ns, host), 3);
  EXPECT_EQ(StealthPickHostVoice(u"ja-JP"_ns, host), 0);  // none: the first
  EXPECT_EQ(StealthPickHostVoice(u""_ns, host), 0);
}

// With no list the engine is stock Firefox: the registry is not born at launch.
// The registry of the main process is one per process and the other tests of
// this file have born it, so the test holds the predicate that
// `profile-after-change` asks.

TEST(StealthSpeechVoices, WithNoListDeclaredTheRegistryIsNotBornAtLaunch)
{
  EXPECT_FALSE(StealthListIsDeclared(""_ns));
  EXPECT_TRUE(StealthListIsDeclared("Microsoft Zira|en-US|0|1"_ns));
}

// The service on the registry of the main process.

TEST(StealthSpeechVoices, TheServiceHoldsTheListInTheRegistryAsTheVoicesOfSapi)
{
  DeclaredVoicesPref list("Microsoft Zira|en-US|0|1,Microsoft David|en-US|0|1");
  RefPtr<nsSynthVoiceRegistry> registry = nsSynthVoiceRegistry::GetInstance();
  RefPtr<StealthSpeechService> service =
      StealthSpeechService::GetInstanceForService();
  service->ApplyList("Microsoft Zira|en-US|0|1,Microsoft David|en-US|0|1"_ns);

  nsTArray<RegistryVoice> voices = RegistryVoices(registry);
  ASSERT_EQ(voices.Length(), 2u);
  EXPECT_TRUE(voices[0].mUri.EqualsLiteral(
      "urn:moz-tts:sapi:Microsoft Zira?en-US"));
  EXPECT_TRUE(voices[0].mName.EqualsLiteral("Microsoft Zira"));
  EXPECT_TRUE(voices[0].mLang.EqualsLiteral("en-US"));
  EXPECT_TRUE(voices[0].mLocal);
  EXPECT_FALSE(voices[0].mDefault);  // no retail Windows says default true
  EXPECT_TRUE(voices[1].mName.EqualsLiteral("Microsoft David"));
}

TEST(StealthSpeechVoices, AChangeOfTheListIsOneNoticeAndTheSameListIsNone)
{
  DeclaredVoicesPref list("Microsoft Zira|en-US|0|1,Microsoft David|en-US|0|1");
  RefPtr<nsSynthVoiceRegistry> registry = nsSynthVoiceRegistry::GetInstance();
  RefPtr<NoticeCounter> notices = new NoticeCounter();

  list.Set("Microsoft Zira|en-US|0|1,Microsoft David|en-US|0|1");
  const uint32_t before = notices->mCount;

  // The same list again: a retail Firefox says nothing.
  list.Set("Microsoft Zira|en-US|0|1,Microsoft David|en-US|0|1");
  EXPECT_EQ(notices->mCount, before);

  // An insertion in the middle: one notice, the new order.
  list.Set(
      "Microsoft Zira|en-US|0|1,Microsoft Elsa|it-IT|0|1,Microsoft David|en-US|0|1");
  EXPECT_EQ(notices->mCount, before + 1);
  EXPECT_FALSE(notices->mHadSubjectOrData);  // the registry's call has none
  nsTArray<RegistryVoice> voices = RegistryVoices(registry);
  ASSERT_EQ(voices.Length(), 3u);
  EXPECT_TRUE(voices[0].mName.EqualsLiteral("Microsoft Zira"));
  EXPECT_TRUE(voices[1].mName.EqualsLiteral("Microsoft Elsa"));
  EXPECT_TRUE(voices[1].mLang.EqualsLiteral("it-IT"));
  EXPECT_TRUE(voices[2].mName.EqualsLiteral("Microsoft David"));

  // Fewer voices: one notice.
  list.Set("Microsoft Elsa|it-IT|0|1");
  EXPECT_EQ(notices->mCount, before + 2);
  EXPECT_EQ(RegistryVoices(registry).Length(), 1u);

  notices->Stop();
}

TEST(StealthSpeechVoices, AServiceOfTheHostPublishesNothingWhileAListIsDeclared)
{
  DeclaredVoicesPref list("Microsoft Zira|en-US|0|1");
  RefPtr<nsSynthVoiceRegistry> registry = nsSynthVoiceRegistry::GetInstance();
  RefPtr<StealthSpeechService> service =
      StealthSpeechService::GetInstanceForService();
  service->ApplyList("Microsoft Zira|en-US|0|1"_ns);
  RefPtr<NoticeCounter> notices = new NoticeCounter();
  RefPtr<FakeHostService> host = new FakeHostService();

  // The voice of the host goes to the table of ours, not to the registry...
  EXPECT_NS_SUCCEEDED(registry->AddVoice(host, u"urn:moz-tts:host:Voice"_ns,
                                         u"Host Voice"_ns, u"en-US"_ns, true,
                                         true));
  EXPECT_EQ(RegistryVoices(registry).Length(), 1u);
  // ... and its `voices changed` is no notice.
  EXPECT_NS_SUCCEEDED(registry->NotifyVoicesChanged());
  EXPECT_EQ(notices->mCount, 0u);

  // Negative control: our own service is not the host, and with no list
  // declared the notice of a host goes through.
  EXPECT_FALSE(StealthDivertHostVoice(service, u"urn:x"_ns, u"x"_ns,
                                      u"en-US"_ns, true, true));
  list.Set("");
  const uint32_t afterEmpty = notices->mCount;  // our own removal said it once
  EXPECT_EQ(afterEmpty, 1u);
  EXPECT_FALSE(StealthDivertHostVoice(host, u"urn:moz-tts:host:Other"_ns,
                                      u"Other"_ns, u"en-US"_ns, true, true));
  EXPECT_FALSE(StealthHostNotifySuppressed());
  EXPECT_NS_SUCCEEDED(registry->NotifyVoicesChanged());
  EXPECT_EQ(notices->mCount, afterEmpty + 1);

  notices->Stop();
}

TEST(StealthSpeechVoices, SpeakSpeaksWithTheVoiceOfTheHostOrFailsWithoutTouchingTheTask)
{
  DeclaredVoicesPref list("Microsoft Zira|en-US|0|1,Microsoft Elsa|it-IT|0|1");
  RefPtr<nsSynthVoiceRegistry> registry = nsSynthVoiceRegistry::GetInstance();
  RefPtr<StealthSpeechService> service =
      StealthSpeechService::GetInstanceForService();
  service->ApplyList("Microsoft Zira|en-US|0|1,Microsoft Elsa|it-IT|0|1"_ns);

  StealthSpeechService::ForgetHostVoicesForTest();

  // The table of the host's voices is empty: the engine of Mozilla's own
  // failing path, and the task (null here: it would crash if touched) is not.
  EXPECT_EQ(service->Speak(u"hello"_ns,
                           u"urn:moz-tts:sapi:Microsoft Zira?en-US"_ns, 1.0f,
                           1.0f, 1.0f, nullptr),
            NS_ERROR_FAILURE);

  // With voices of the host, it speaks with the one of the same language, and
  // with the same task.
  RefPtr<FakeHostService> host = new FakeHostService();
  registry->AddVoice(host, u"urn:moz-tts:host:Deutsch"_ns, u"Deutsch"_ns,
                     u"de-DE"_ns, true, true);
  registry->AddVoice(host, u"urn:moz-tts:host:Italiano"_ns, u"Italiano"_ns,
                     u"it-IT"_ns, true, true);
  nsISpeechTask* task = reinterpret_cast<nsISpeechTask*>(uintptr_t(0x1000));
  EXPECT_NS_SUCCEEDED(
      service->Speak(u"ciao"_ns, u"urn:moz-tts:sapi:Microsoft Elsa?it-IT"_ns,
                     1.0f, 1.0f, 1.0f, task));
  EXPECT_EQ(host->mSpeaks, 1u);
  EXPECT_TRUE(host->mUri.EqualsLiteral("urn:moz-tts:host:Italiano"));
  EXPECT_EQ(host->mTask, task);
  StealthSpeechService::ForgetHostVoicesForTest();
}

// The category: the backends a port adds are a decision, not an accident.

TEST(StealthSpeechVoices, TheCategoryHoldsOnlyTheBackendsWeKnow)
{
  nsCOMPtr<nsICategoryManager> catMan =
      do_GetService(NS_CATEGORYMANAGER_CONTRACTID);
  ASSERT_TRUE(catMan);
  nsCOMPtr<nsISimpleEnumerator> entries;
  ASSERT_NS_SUCCEEDED(catMan->EnumerateCategory(
      "speech-synth-started", getter_AddRefs(entries)));
  const char* const kKnown[] = {
      "Sapi Speech Synth",  "SpeechDispatcher Speech Synth",
      "OSX Speech Synth",   "Android Speech Synth",
      "Fake Speech Synth",  "Stealth Speech Synth",
  };
  bool ours = false;
  bool more = false;
  while (NS_SUCCEEDED(entries->HasMoreElements(&more)) && more) {
    nsCOMPtr<nsISupports> item;
    ASSERT_NS_SUCCEEDED(entries->GetNext(getter_AddRefs(item)));
    nsCOMPtr<nsICategoryEntry> entry = do_QueryInterface(item);
    ASSERT_TRUE(entry);
    nsAutoCString name;
    ASSERT_NS_SUCCEEDED(entry->GetEntry(name));
    bool known = false;
    for (const char* k : kKnown) {
      known = known || name.EqualsASCII(k);
    }
    EXPECT_TRUE(known) << "a speech backend we do not know: " << name.get();
    ours = ours || name.EqualsLiteral("Stealth Speech Synth");
  }
  EXPECT_TRUE(ours);
}

}  // namespace mozilla::dom
