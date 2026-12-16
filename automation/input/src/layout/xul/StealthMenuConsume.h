/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthMenuConsume_h
#define StealthMenuConsume_h

// nsMenuPopupFrame::ConsumeOutsideClicks answers "never" on Windows for the
// popups of a menu, of a popupset and of a menu button, so that a click
// outside such a menu both closes it and reaches what it hit. The branch is
// compiled on Windows only; the engine on another platform answers as the
// Windows build does (the one included by nsMenuPopupFrame.cpp alone).

#include "StealthDeclarationGate.h"
#include "mozilla/dom/Element.h"
#include "mozilla/dom/NodeInfo.h"
#include "nsGkAtoms.h"
#include "nsIContent.h"
#include "nsNameSpaceManager.h"

// STEALTH-MIRROR(consumeoutsideclicks-never) nsMenuPopupFrame::ConsumeOutsideClicks, nsMenuPopupFrame.cpp:1951-1962 at FIREFOX_159_0_RELEASE
// True when the engine is on, the build is not Windows (where Mozilla's own
// branch answers) and the Windows branch would answer "never" for this popup's
// parent.
inline bool StealthWindowsMenuNeverConsumes(mozilla::dom::NodeInfo* aNodeInfo,
                                            nsIContent* aParentContent) {
#ifdef XP_WIN
  return false;
#else
  if (!mozilla::gfx::StealthEngineActive()) {
    return false;
  }
  return aNodeInfo->Equals(nsGkAtoms::menu, kNameSpaceID_XUL) ||
         aNodeInfo->Equals(nsGkAtoms::popupset, kNameSpaceID_XUL) ||
         ((aNodeInfo->Equals(nsGkAtoms::button, kNameSpaceID_XUL) ||
           aNodeInfo->Equals(nsGkAtoms::toolbarbutton, kNameSpaceID_XUL)) &&
          aParentContent->AsElement()->AttrValueIs(
              kNameSpaceID_None, nsGkAtoms::type, nsGkAtoms::menu,
              eCaseMatters));
#endif
}

#endif  // StealthMenuConsume_h
