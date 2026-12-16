/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The window store of an engine window is the one retail Firefox on Windows
// has after its main window was maximized. The engine's main window is always
// declared maximized, and retail stores, 500 ms after the maximize
// (AppWindow::WindowResized), sizemode "maximized" and the restored size of
// the window; every new browser window reads that store in
// AppWindow::GetPersistentValue and maximizes (the size and position it is
// given first are the restored ones). The write stays Mozilla's. The read of
// the browser window's main-window entry is answered here with the store of
// a maximized main window (gfx::StealthStoredMainWindow); any other entry and
// the engine off are Mozilla's value. The conversion that follows the read
// (ConvertWindowSize) stays Mozilla's. Header-only and included by
// AppWindow.cpp alone.

#ifndef STEALTH_APPWINDOW_STATE_H_
#define STEALTH_APPWINDOW_STATE_H_

#include "StealthDeclarationGate.h"
#include "mozilla/Maybe.h"
#include "mozilla/dom/Document.h"
#include "mozilla/dom/Element.h"
#include "nsGkAtoms.h"
#include "nsIAppWindow.h"
#include "nsIDocShell.h"
#include "nsIDocumentViewer.h"
#include "nsIURI.h"
#include "nsString.h"

// Is aWindow the document of the browser window, the entry of the window
// store that a maximized main window fills (the same two keys as
// AppWindow::GetDocXulStoreKeys gives)?
inline bool StealthIsBrowserMainWindow(nsIAppWindow* aWindow) {
  nsCOMPtr<nsIDocShell> docShell;
  if (NS_FAILED(aWindow->GetDocShell(getter_AddRefs(docShell))) || !docShell) {
    return false;
  }
  nsCOMPtr<nsIDocumentViewer> viewer;
  docShell->GetDocViewer(getter_AddRefs(viewer));
  const mozilla::dom::Document* document =
      viewer ? viewer->GetDocument() : nullptr;
  mozilla::dom::Element* root = document ? document->GetRootElement() : nullptr;
  nsIURI* uri = document ? document->GetDocumentURI() : nullptr;
  if (!root || !uri) {
    return false;
  }
  nsAutoString id;
  root->GetId(id);
  nsAutoCString spec;
  return id.EqualsLiteral("main-window") && NS_SUCCEEDED(uri->GetSpec(spec)) &&
         spec.EqualsLiteral("chrome://browser/content/browser.xhtml");
}

// AppWindow::GetPersistentValue, after the store was read into aValue (aRead is
// the result of the read): for the browser window's sizemode, width, height,
// screenX and screenY, the value of the store of a maximized main window.
inline void StealthPersistedValue(nsIAppWindow* aWindow, const nsAtom* aAttr,
                                  nsAString& aValue, nsresult aRead) {
  if (NS_FAILED(aRead)) {
    return;
  }
  const bool size = aAttr == nsGkAtoms::width || aAttr == nsGkAtoms::height;
  const bool position = aAttr == nsGkAtoms::screenX || aAttr == nsGkAtoms::screenY;
  if (!size && !position && aAttr != nsGkAtoms::sizemode) {
    return;
  }
  const mozilla::Maybe<mozilla::gfx::StealthStoredWindow> stored =
      mozilla::gfx::StealthStoredMainWindow();
  if (!stored || !StealthIsBrowserMainWindow(aWindow)) {
    return;
  }
  if (aAttr == nsGkAtoms::sizemode) {
    aValue.AssignLiteral("maximized");
    return;
  }
  int32_t number = stored->mScreenX;
  if (aAttr == nsGkAtoms::width) {
    number = stored->mOuter.width;
  } else if (aAttr == nsGkAtoms::height) {
    number = stored->mOuter.height;
  } else if (aAttr == nsGkAtoms::screenY) {
    number = stored->mScreenY;
  }
  aValue.Truncate();
  aValue.AppendInt(number);
}

#endif  // STEALTH_APPWINDOW_STATE_H_
