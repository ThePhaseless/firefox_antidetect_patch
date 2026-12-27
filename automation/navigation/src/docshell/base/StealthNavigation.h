/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef docshell_base_StealthNavigation_h
#define docshell_base_StealthNavigation_h

#include <stdint.h>

#include "nscore.h"

class nsDocShell;
class nsDocShellLoadState;
class nsIContent;
class nsISupports;

// STEALTHFOX (juggler): notifications Juggler needs from the navigation
// machinery. Observer notifications: nothing a page can see.

// One navigation as nsDocShell::InternalLoad starts it, built right before
// DoURILoad. It notifies when the navigation is not a javascript: URL (the
// scheme of the load state's URI, read here). A same-document navigation never
// gets here: InternalLoad returns before DoURILoad when `sameDocument` is still
// true after HandleSameDocumentNavigation, and nothing writes it after. In a
// notifying one:
// - building it reports 'juggler-navigation-started-renderer' for aDocShell,
//   which drives the Juggler protocol's Page.navigationStarted and,
//   ultimately, Page.ready;
// - Failed(), called when DoURILoad fails and before the error page is
//   loaded, reports 'juggler-navigation-failed-renderer' with the load
//   identifier and the status. A navigation Firefox refuses before any
//   channel reports progress (a restricted port, an unknown protocol) ends
//   there and nowhere else, so Juggler ends it with its reason.
// It lives on InternalLoad's stack, as aDocShell and aLoadState do.
class StealthNavigationLoad final {
 public:
  StealthNavigationLoad(nsDocShell* aDocShell, nsDocShellLoadState* aLoadState);
  void Failed(nsresult aStatus);

 private:
  nsDocShell* const mDocShell;
  nsDocShellLoadState* const mLoadState;
  const bool mNotify;
};

// The two notifications of one PLANNED navigation: a link click or a form
// submission is an OnLinkClickEvent that runs after the input that caused it
// returns; from 157 a form submission is one too
// (dom.forms.submit_async_navigation, true as in the retail). Juggler reports
// the plan as Page.linkClicked "before" and its end as "after"
// (juggler/content/PageAgent.js), so a client can tell an action that is about
// to navigate from one that is not: without it the POST of a submitted form was
// announced after page.click() had returned.
//
// It is a member of OnLinkClickEvent, declared after the content it names.
// Building it sends the "before" (topic 'juggler-link-click'):
// nsDocShell::OnLinkClickWithLoadState builds the event and dispatches it in the
// same synchronous step. Every "before" gets exactly one "after" (topic
// 'juggler-link-click-sync'), sent when the navigation starts (Run, once
// OnLinkClickSync has started it) or, for a plan that starts none (another
// submission replaced it, the event is dropped), when the event dies, so a
// client waiting on the pair is never left waiting.
class StealthPlannedNavigation final {
 public:
  explicit StealthPlannedNavigation(nsIContent* aContent);
  ~StealthPlannedNavigation() { Done(); }

  StealthPlannedNavigation(const StealthPlannedNavigation&) = delete;
  StealthPlannedNavigation& operator=(const StealthPlannedNavigation&) = delete;

  // Sends the "after", once, whichever of Run and the destructor comes first.
  void Done();

 private:
  // Not owned: the event's own reference to it outlives this member.
  nsIContent* const mContent;
  bool mNotified = false;
};

#endif  // docshell_base_StealthNavigation_h
