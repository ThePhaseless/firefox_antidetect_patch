/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "JugglerFrameNameTeller.h"
#include "mozilla/DoublyLinkedList.h"
#include "mozilla/ErrorResult.h"
#include "mozilla/dom/DOMParser.h"
#include "mozilla/dom/Document.h"
#include "mozilla/dom/Element.h"
#include "nsCOMPtr.h"
#include "nsComponentManagerUtils.h"
#include "nsIJugglerFrameName.h"

using namespace mozilla;
using namespace mozilla::dom;

// A page can change the name of a frame element as often as it likes, and time the loop.
TEST(StealthJugglerFrameName, ALoopOfChangesInOneTaskIsSaidTwiceAtMost)
{
  JugglerFrameNameTeller teller;
  uint32_t said = 0;
  nsAutoString name;
  for (int i = 0; i < 100000; ++i) {
    name.Truncate();
    name.AppendInt(i);
    if (teller.OnChange()) {
      said += teller.Take(name);
    }
  }
  teller.OnTaskEnd();
  said += teller.Take(name);
  EXPECT_EQ(said, 2u);

  // The next task says its first change again, and a name that was the last one said is not said twice.
  EXPECT_TRUE(teller.OnChange());
  EXPECT_FALSE(teller.Take(name));
  EXPECT_FALSE(teller.OnChange());
  teller.OnTaskEnd();
  teller.Forget();
  EXPECT_TRUE(teller.Take(name));
}

static uint32_t ObserversOf(nsINode* aNode) {
  uint32_t count = 0;
  if (auto* observers = aNode->GetMutationObservers()) {
    for (auto iter = observers->begin(); iter != observers->end(); ++iter) {
      ++count;
    }
  }
  return count;
}

// A frame element that is moved in its document is watched again each time: it keeps one observer.
TEST(StealthJugglerFrameName, AFrameElementHasOneObserverHoweverOftenItIsWatched)
{
  IgnoredErrorResult rv;
  RefPtr<DOMParser> parser = DOMParser::CreateWithoutGlobal(rv);
  ASSERT_FALSE(rv.Failed());
  nsCOMPtr<Document> document = parser->ParseFromStringInternal(
      u"<!doctype html><body><iframe id=\"a\"></iframe></body>"_ns, SupportedType::Text_html, rv);
  ASSERT_FALSE(rv.Failed());
  RefPtr<Element> frame = document->GetElementById(u"a"_ns);
  ASSERT_TRUE(frame);
  nsCOMPtr<nsINode> parent = frame->GetParentNode();
  nsCOMPtr<nsIJugglerFrameName> names = do_CreateInstance("@mozilla.org/juggler/frame-name;1");
  ASSERT_TRUE(names);

  const uint32_t before = ObserversOf(frame);
  for (int i = 0; i < 10; ++i) {
    parent->RemoveChild(*frame, rv);
    parent->AppendChild(*frame, rv);
    ASSERT_FALSE(rv.Failed());
    ASSERT_EQ(names->Watch(frame), NS_OK);
  }
  EXPECT_EQ(ObserversOf(frame), before + 1);
}
