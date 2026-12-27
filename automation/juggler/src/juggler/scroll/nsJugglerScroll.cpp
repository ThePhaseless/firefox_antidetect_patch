/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsJugglerScroll.h"

#include "mozilla/PresShell.h"
#include "mozilla/dom/Document.h"
#include "mozilla/dom/Element.h"
#include "mozilla/dom/ElementInlines.h"
#include "nsContainerFrame.h"
#include "nsIFrame.h"
#include "nsLayoutUtils.h"
#include "nsPresContext.h"

namespace mozilla {

NS_IMPL_ISUPPORTS(nsJugglerScroll, nsIJugglerScroll)

MOZ_CAN_RUN_SCRIPT_BOUNDARY NS_IMETHODIMP nsJugglerScroll::ScrollIntoViewIfNeeded(
    dom::Element* aElement, bool aHasRect, double aX, double aY, double aWidth, double aHeight) {
  NS_ENSURE_ARG(aElement);
  RefPtr<dom::Element> element = aElement;
  RefPtr<dom::Document> document = element->GetComposedDoc();
  NS_ENSURE_TRUE(document, NS_ERROR_NOT_AVAILABLE);
  document->FlushPendingNotifications(FlushType::Layout);
  RefPtr<PresShell> presShell = document->GetPresShell();
  NS_ENSURE_TRUE(presShell, NS_ERROR_NOT_AVAILABLE);

  nsIFrame* frame = element->GetPrimaryFrame();
  // An element with no box of its own (display: contents) is reached through the box around it: a rect says where it is.
  for (dom::Element* e = element; aHasRect && !frame && e; e = e->GetFlattenedTreeParentElement()) {
    frame = e->GetPrimaryFrame();
  }
  NS_ENSURE_TRUE(frame, NS_ERROR_NOT_AVAILABLE);

  Maybe<nsRect> rect;
  if (aHasRect) {
    nsIFrame* clientRectFrame = nsLayoutUtils::GetContainingBlockForClientRect(frame);
    // The rect is given to the walk relative to a frame, and the walk starts by scrolling that frame when it scrolls: a point of an
    // element that scrolls its own content would move the content. And a frame inside an SVG has no place in the frame tree that the
    // walk can add up. Both start from the frame around them.
    while (frame->GetParent() && frame->HasAnyStateBits(NS_FRAME_SVG_LAYOUT)) {
      frame = frame->GetParent();
    }
    if (frame->GetParent() && frame->IsScrollContainerOrSubclass()) {
      frame = frame->GetParent();
    }
    nsRect wanted(nsPresContext::CSSPixelsToAppUnits(float(aX)), nsPresContext::CSSPixelsToAppUnits(float(aY)),
                  nsPresContext::CSSPixelsToAppUnits(float(aWidth)), nsPresContext::CSSPixelsToAppUnits(float(aHeight)));
    // A box with no image in the frame's own space (scale(0)) is left to the whole element.
    if (nsLayoutUtils::TransformRect(clientRectFrame, frame, wanted) == nsLayoutUtils::TRANSFORM_SUCCEEDED) {
      rect.emplace(wanted);
    }
  }

  const AxisScrollParams axis(WhereToScroll::Center, WhenToScroll::IfNotFullyVisible);
  presShell->ScrollFrameIntoView(frame, rect, axis, axis, ScrollFlags::ScrollOverflowHidden);
  return NS_OK;
}

}  // namespace mozilla
