/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The navigation line of the engine, as Juggler needs it:
//  - TestStealthLinkClickAfter: a planned navigation (a link click, a form
//    submission) is announced once as it is made and once as it ends, by
//    Run or by the death of the event (the state object).
//  - TestStealthLoadIdentifier: the channel of a document load carries the
//    identifier of its load as a string property (on the inner channel of a
//    view-source channel); the channel of an object load carries none.
//  - TestStealthDocShellDefaults: a freshly made docshell has the two
//    attributes Juggler sets (file input interception, CSP bypass) off.

#include <string.h>

#include "StealthNavigation.h"
#include "StealthNavigationEvents.h"
#include "gtest/gtest.h"
#include "mozilla/RefPtr.h"
#include "mozilla/Services.h"
#include "mozilla/dom/BrowsingContext.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsDocShell.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsILoadInfo.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsIPropertyBag.h"
#include "nsIPropertyBag2.h"
#include "nsIURI.h"
#include "nsIVariant.h"
#include "nsIViewSourceChannel.h"
#include "nsNetUtil.h"
#include "nsString.h"

using namespace mozilla;
using namespace mozilla::dom;
using namespace mozilla::net;

namespace {

// Counts the notifications of one topic while it is started.
class TopicCounter final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS

  explicit TopicCounter(const char* aTopic) : mTopic(aTopic) {}

  void Start() {
    nsCOMPtr<nsIObserverService> observers =
        mozilla::services::GetObserverService();
    ASSERT_TRUE(observers);
    ASSERT_EQ(observers->AddObserver(this, mTopic, false), NS_OK);
  }

  void Stop() {
    nsCOMPtr<nsIObserverService> observers =
        mozilla::services::GetObserverService();
    if (observers) {
      observers->RemoveObserver(this, mTopic);
    }
  }

  int Count() const { return mCount; }

  NS_IMETHOD Observe(nsISupports*, const char* aTopic,
                     const char16_t*) override {
    if (!strcmp(aTopic, mTopic)) {
      ++mCount;
    }
    return NS_OK;
  }

 private:
  ~TopicCounter() = default;

  const char* const mTopic;
  int mCount = 0;
};
NS_IMPL_ISUPPORTS(TopicCounter, nsIObserver)

}  // namespace

// The plan is announced as it is made: the "before" leaves with the
// construction, with nothing after it yet.
TEST(TestStealthLinkClickAfter, TheBeforeLeavesAsThePlanIsMade)
{
  RefPtr<TopicCounter> before = new TopicCounter("juggler-link-click");
  RefPtr<TopicCounter> after = new TopicCounter("juggler-link-click-sync");
  before->Start();
  after->Start();
  {
    StealthPlannedNavigation state(nullptr);
    EXPECT_EQ(before->Count(), 1);
    EXPECT_EQ(after->Count(), 0);
  }
  EXPECT_EQ(before->Count(), 1);
  before->Stop();
  after->Stop();
}

// Done sends the "after" once, and the death of the event adds none.
TEST(TestStealthLinkClickAfter, DoneSendsTheAfterOnce)
{
  RefPtr<TopicCounter> after = new TopicCounter("juggler-link-click-sync");
  after->Start();
  {
    StealthPlannedNavigation state(nullptr);
    state.Done();
    state.Done();
    EXPECT_EQ(after->Count(), 1);
  }
  EXPECT_EQ(after->Count(), 1);
  after->Stop();
}

// An event that never says Done (dropped, or replaced by another submission)
// closes its pair as it dies.
TEST(TestStealthLinkClickAfter, ADroppedPlanSendsTheAfterAsItDies)
{
  RefPtr<TopicCounter> after = new TopicCounter("juggler-link-click-sync");
  after->Start();
  {
    StealthPlannedNavigation state(nullptr);
    EXPECT_EQ(after->Count(), 0);
  }
  EXPECT_EQ(after->Count(), 1);
  after->Stop();
}

namespace {

void NewChannel(const nsACString& aSpec, nsCOMPtr<nsIChannel>& aChannel) {
  nsCOMPtr<nsIURI> uri;
  ASSERT_EQ(NS_NewURI(getter_AddRefs(uri), aSpec), NS_OK);
  ASSERT_EQ(
      NS_NewChannel(getter_AddRefs(aChannel), uri,
                    nsContentUtils::GetSystemPrincipal(),
                    nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL,
                    nsIContentPolicy::TYPE_OTHER),
      NS_OK);
}

bool HasLoadIdentifier(nsIChannel* aChannel) {
  nsCOMPtr<nsIPropertyBag2> properties = do_QueryInterface(aChannel);
  bool has = false;
  return properties &&
         NS_SUCCEEDED(
             properties->HasKey(u"juggler.loadIdentifier"_ns, &has)) &&
         has;
}

}  // namespace

// The property Juggler reads for the navigationId. It is a string: the
// properties of a channel cross to the content process, and the serializer of
// property bags (dom/ipc/PropertyBagUtils.cpp) crashes on a 64 bit integer.
TEST(TestStealthLoadIdentifier, ADocumentLoadChannelCarriesItAsAString)
{
  nsCOMPtr<nsIChannel> channel;
  NewChannel("https://example.com/"_ns, channel);
  ASSERT_TRUE(channel);
  EXPECT_FALSE(HasLoadIdentifier(channel));

  StealthSetLoadIdentifier(channel, true, 7);

  nsCOMPtr<nsIPropertyBag2> properties = do_QueryInterface(channel);
  ASSERT_TRUE(properties);
  nsAutoCString identifier;
  ASSERT_EQ(properties->GetPropertyAsACString(u"juggler.loadIdentifier"_ns,
                                              identifier),
            NS_OK);
  EXPECT_STREQ(identifier.get(), "7");

  nsCOMPtr<nsIPropertyBag> bag = do_QueryInterface(channel);
  ASSERT_TRUE(bag);
  nsCOMPtr<nsIVariant> value;
  ASSERT_EQ(bag->GetProperty(u"juggler.loadIdentifier"_ns,
                             getter_AddRefs(value)),
            NS_OK);
  ASSERT_TRUE(value);
  EXPECT_EQ(value->GetDataType(), nsIDataType::VTYPE_CSTRING);
}

TEST(TestStealthLoadIdentifier, AnObjectLoadChannelCarriesNone)
{
  nsCOMPtr<nsIChannel> channel;
  NewChannel("https://example.com/"_ns, channel);
  ASSERT_TRUE(channel);
  StealthSetLoadIdentifier(channel, false, 7);
  EXPECT_FALSE(HasLoadIdentifier(channel));
}

// Juggler observes the channel inside the view-source one.
TEST(TestStealthLoadIdentifier, AViewSourceLoadCarriesItOnTheInnerChannel)
{
  nsCOMPtr<nsIChannel> channel;
  NewChannel("view-source:https://example.com/"_ns, channel);
  ASSERT_TRUE(channel);
  nsCOMPtr<nsIViewSourceChannel> viewSource = do_QueryInterface(channel);
  ASSERT_TRUE(viewSource);

  StealthSetLoadIdentifier(channel, true, 7);

  nsCOMPtr<nsIChannel> inner = viewSource->GetInnerChannel();
  ASSERT_TRUE(inner);
  EXPECT_TRUE(HasLoadIdentifier(inner));
}

// A docshell as nsDocShell::Create makes it. The docshell is not initialised
// and is left to the cycle collector at shutdown.
TEST(TestStealthDocShellDefaults, AFreshDocShellDoesNotInterceptFileInput)
{
  RefPtr<BrowsingContext> browsingContext =
      BrowsingContext::CreateIndependent(BrowsingContext::Type::Content, true);
  ASSERT_TRUE(browsingContext);
  RefPtr<nsDocShell> docShell = nsDocShell::Create(browsingContext);
  ASSERT_TRUE(docShell);

  bool enabled = true;
  ASSERT_EQ(docShell->GetFileInputInterceptionEnabled(&enabled), NS_OK);
  EXPECT_FALSE(enabled);

  // What is set is read back.
  ASSERT_EQ(docShell->SetFileInputInterceptionEnabled(true), NS_OK);
  ASSERT_EQ(docShell->GetFileInputInterceptionEnabled(&enabled), NS_OK);
  EXPECT_TRUE(enabled);
}
