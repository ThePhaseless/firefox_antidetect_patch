/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsJugglerFrameName.h"

#include "JugglerFrameNameTeller.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/Services.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/BrowsingContext.h"
#include "mozilla/dom/Element.h"
#include "nsContentUtils.h"
#include "nsFrameLoaderOwner.h"
#include "nsGkAtoms.h"
#include "nsIObserverService.h"
#include "nsQueryObject.h"
#include "nsTHashMap.h"
#include "nsStubMutationObserver.h"
#include "nsThreadUtils.h"

namespace mozilla {

namespace {

class FrameNameObserver;

// The observer of each watched element: one for each, so a frame element that is moved in its document N times says a change once, not
// N times. It holds nothing: an observer takes itself out when its element goes.
using Observers = nsTHashMap<nsPtrHashKey<const dom::Element>, FrameNameObserver*>;
StaticAutoPtr<Observers> sObservers;

// Owns itself: the element keeps no reference to its observers, and this one keeps none to the element. It goes when the element does.
class FrameNameObserver final : public nsStubMutationObserver {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIMUTATIONOBSERVER_ATTRIBUTECHANGED
  NS_DECL_NSIMUTATIONOBSERVER_NODEWILLBEDESTROYED

  explicit FrameNameObserver(dom::Element* aElement) : mElement(aElement) {
    SetEnabledCallbacks(kAttributeChanged | kNodeWillBeDestroyed);
  }

  // Says it to whoever listens now, whether or not it was said before.
  void SayAgain(dom::Element* aElement) {
    mTeller.Forget();
    Say(aElement);
  }

 private:
  ~FrameNameObserver() = default;

  // Once nothing else runs script, never from inside the change: what the page does with its attribute is done before the name is said,
  // and no microtask is queued.
  void Say(dom::Element* aElement) {
    nsContentUtils::AddScriptRunner(NS_NewRunnableFunction("juggler::SayFrameName", [self = RefPtr{this}, element = RefPtr{aElement}] {
      RefPtr<nsFrameLoaderOwner> owner = do_QueryObject(element);
      RefPtr<dom::BrowsingContext> frame = owner ? owner->GetExtantBrowsingContext() : nullptr;
      nsCOMPtr<nsIObserverService> observers = services::GetObserverService();
      if (!frame || !observers) {
        return;
      }
      nsAutoString name;
      element->GetAttr(nsGkAtoms::name, name);
      if (name.IsEmpty()) {
        element->GetAttr(nsGkAtoms::id, name);
      }
      if (self->mTeller.Take(name)) {
        observers->NotifyObservers(ToSupports(frame.get()), "juggler-frame-name", name.get());
      }
    }));
  }

  dom::Element* const mElement;  // Compared, never followed.
  JugglerFrameNameTeller mTeller;
};

NS_IMPL_ISUPPORTS(FrameNameObserver, nsIMutationObserver)

void FrameNameObserver::AttributeChanged(dom::Element* aElement, int32_t aNameSpaceID, nsAtom* aAttribute, AttrModType aModType,
                                         const nsAttrValue* aOldValue) {
  // The observer of a node hears its whole subtree: the fallback content of a frame element is not the frame.
  if (aElement != mElement || aNameSpaceID != kNameSpaceID_None || (aAttribute != nsGkAtoms::name && aAttribute != nsGkAtoms::id) ||
      !mTeller.OnChange()) {
    return;
  }
  Say(aElement);
  // The end of the task: no microtask and no event of the page's queue, which the page could order against its own.
  nsContentUtils::RunInStableState(NS_NewRunnableFunction("juggler::EndOfFrameNameTask", [self = RefPtr{this}, element = RefPtr{aElement}] {
    self->mTeller.OnTaskEnd();
    self->Say(element);
  }));
}

void FrameNameObserver::NodeWillBeDestroyed(nsINode* aNode) {
  RefPtr<FrameNameObserver> self = dont_AddRef(this);
  if (sObservers) {
    sObservers->Remove(static_cast<const dom::Element*>(aNode->AsElement()));
  }
  aNode->RemoveMutationObserver(this);
}

}  // namespace

NS_IMPL_ISUPPORTS(nsJugglerFrameName, nsIJugglerFrameName)

NS_IMETHODIMP nsJugglerFrameName::Watch(dom::Element* aFrameElement) {
  NS_ENSURE_ARG(aFrameElement);
  if (!sObservers) {
    sObservers = new Observers();
    ClearOnShutdown(&sObservers);
  }
  FrameNameObserver*& observer = sObservers->LookupOrInsert(aFrameElement, nullptr);
  if (!observer) {
    observer = new FrameNameObserver(aFrameElement);
    NS_ADDREF(observer);  // Released in NodeWillBeDestroyed.
    aFrameElement->AddMutationObserver(observer);
  }
  observer->SayAgain(aFrameElement);
  return NS_OK;
}

}  // namespace mozilla
