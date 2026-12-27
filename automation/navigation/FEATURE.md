# automation/navigation

Category: juggler
Prefs: none read directly
Test: gtest TestStealthLinkClickAfter.*, TestStealthLoadIdentifier.* and TestStealthDocShellDefaults.* (docshell/base/test/gtest, in the default gtest filter of the candidate); node juggler/tests/the_navigation_id_of_a_request_is_read_from_the_property_of_its_channel.test.mjs (NetworkObserver reads the load identifier from the channel); node juggler/tests/navigation_refused_before_a_channel.test.mjs (FrameTree's answer, and the only entry of the load); wrapper e2e tests/test_navigation_response.py::test_navigation_answers_with_a_real_response (the start of a navigation, both sides, and the load identifier on the response), tests/test_goto_script_redirect_e2e.py (a redirect keeps the load identifier), tests/test_a_click_waits_for_the_navigation_it_plans_e2e.py and tests/test_a_planned_navigation_is_closed_however_it_ends_e2e.py (the "before" and "after" of a planned navigation), tests/test_a_site_with_no_https_is_opened_by_goto_e2e.py (the fallback load of HTTPS-First is named), node juggler/tests/an_https_first_fallback_is_named_in_the_abort_of_the_load_it_replaces.test.mjs, tests/test_a_goto_to_a_refused_port_ends_with_its_reason_e2e.py (a navigation refused before any channel ends with its reason), tests/test_a_navigation_that_moved_is_told_by_the_engine_e2e.py (a load that the parent moves to another process is told, with the process it left); node juggler/tests/navigation_hook_runs_only_for_a_load_that_leaves_the_document.test.mjs (a same-document load never reaches the start hook of the renderer)

## What it does

It makes the navigation events of Firefox reach Juggler, and carries the identifier of a load through the network layer. Only observer
notifications and one property on the channel: nothing a page can read, no network byte changes. Every notification goes through
`StealthNotifyObservers` (`StealthNavigationEvents.h`).

- The start of a top-level load, browser side (`juggler-navigation-started-browser`, subject the browsing context, data the load
  identifier as a decimal string): `CanonicalBrowsingContext::LoadURI` calls `StealthNotifyNavigationStarted` right before Mozilla's
  `LoadURI(loadState, true)`, after the `GetIsCaptivePortalTab` block, where the local `loadState` exists. It is the entry point of
  `Page.navigate` (`browsingContext.loadURI`), and Juggler listens only while that call runs.
- The start and the failure of a load, renderer side. Two anchors in `nsDocShell::InternalLoad`, around Mozilla's call of `DoURILoad`:
  `StealthNavigationLoad stealthLoad(this, aLoadState);` right before `rv = DoURILoad(...)` reports
  `juggler-navigation-started-renderer` unless the navigation is a `javascript:` URL. A same-document navigation never reaches the line:
  `InternalLoad` returns before `DoURILoad` whenever `sameDocument` is still true (a node test reads `InternalLoad` and proves it).
  `stealthLoad.Failed(rv);` first in the `if (NS_FAILED(rv))` branch reports `juggler-navigation-failed-renderer` with the load
  identifier and the status, before `InternalLoad` shows the error page: a navigation Firefox refuses before any channel (a restricted
  port, an unknown protocol) ends there and nowhere else.
- Planned navigations: a link click or a form submission is an `OnLinkClickEvent` that runs after the input that caused it returns.
  Juggler reports the plan as `Page.linkClicked` "before" (`juggler-link-click`) and its end as "after" (`juggler-link-click-sync`), so
  a client can tell an action that is about to navigate from one that is not. The event holds a `StealthPlannedNavigation` (member
  `mStealth`, built from the event's content): building it sends the "before", and it sends exactly one "after" per "before": from
  `mStealth.Done();` before the final `return NS_OK;` of `Run`, or from its destructor when the event dies without getting there
  (cancelled, or its document destroyed). A cancelled plan is released before the plan that replaced it runs, so its "after" comes first.
- A load that moves to another process: `StealthNotifyNavigationMoved`, first in `TriggerProcessSwitch`; the conditions for telling a
  move are in our header.
- The HTTPS-First fallback: when the parent ends a load HTTPS-First had upgraded and starts the same address over in http,
  `StealthNotifyHttpsFirstFallback` tells the two load identifiers (`juggler-navigation-https-first-fallback`), so that the client
  follows the fallback instead of ending the navigation with the abort. One anchor in `MaybeHandleLoadErrorWithURIFixup`, on the
  HTTPS-First branch.
- The load identifier. `StealthSetLoadIdentifier`, on the line after `DocumentLoadListener::Open` creates the channel of a document
  load, writes it as the channel property `juggler.loadIdentifier` (a decimal string: a 64 bit integer property cannot cross processes).
  Mozilla copies the properties of a channel to the channel that replaces it (a redirect, an internal redirect, a service worker, a
  proxy failover), so the number follows the load; a process switch keeps the same channel in the parent. A view-source channel has no
  property bag, so the property goes on the channel it wraps. An object load gets none. `NetworkObserver.js` reads it from the channel
  and answers `0` when there is none; it observes only HTTP channels.

## Hooks in Mozilla files

- `docshell/base/CanonicalBrowsingContext.cpp`: include of `StealthNavigationEvents.h`; `StealthNotifyNavigationStarted` before
  `LoadURI(loadState, true);` in `LoadURI`.
- `docshell/base/nsDocShell.cpp`: include of `StealthNavigation.h`; `StealthNavigationLoad stealthLoad(...)` and
  `stealthLoad.Failed(rv);` in `InternalLoad`; member `StealthPlannedNavigation mStealth{mContent};` and `mStealth.Done();` in
  `OnLinkClickEvent`. `DoURILoad` is Mozilla's, untouched.
- `docshell/base/moz.build`: `StealthNavigation.cpp`. `docshell/base/test/gtest/moz.build`: `include("stealth.build")`.
- `netwerk/ipc/DocumentLoadListener.cpp`: include of `StealthNavigationEvents.h`; `StealthSetLoadIdentifier` in `Open`;
  `StealthNotifyNavigationMoved` in `TriggerProcessSwitch`; `StealthNotifyHttpsFirstFallback` in `MaybeHandleLoadErrorWithURIFixup`.

## Shape

chosen: hooks=13 files=5 removed=0 conflicts=0; the load identifier as an attribute of nsILoadInfo: hooks=18 files=9 removed=0 conflicts=0; why Mozilla already copies the properties of a channel to the channel that replaces it, so one line at the creation of the channel is enough.

The other shape also touches `netwerk/base/nsILoadInfo.idl`, `netwerk/base/LoadInfo.h`, `netwerk/base/LoadInfo.cpp` and `netwerk/base/moz.build`, and needs a call in the copy constructor of `LoadInfo` and accessors for `TRRLoadInfo`.
`HttpBaseChannel::SetupReplacementChannel` (redirect, internal redirect, service worker, proxy failover) and `nsBaseChannel::Redirect` carry the properties of the old channel to the new one, and a process switch keeps the channel in the parent.
The property is a string because `DocumentLoadListener` sends the properties of a channel to the content process and a 64 bit integer cannot cross that boundary; `nsViewSourceChannel` has no property bag, so the property goes on its inner channel.
