# automation/juggler

Category: build
Prefs: none read directly
Test: wrapper:tests/test_fission_iframe_crash_e2e.py::test_the_crash_of_an_iframe_s_process_leaves_the_tab (the tab stays open after an iframe's process crashes; without the data the observer closes it); node `juggler/tests/crashed_iframe_keeps_the_tab.test.mjs`; gtest `StealthFrameCrash.*`; every wrapper e2e for the `/juggler` directory (without it the engine has no automation: all red); node `juggler/tests/a_press_the_door_consumed_is_answered_at_once.test.mjs`, `a_wheel_a_popup_consumed_is_not_sent.test.mjs`, `a_menu_closes_on_the_press_never_on_the_release_or_a_move.test.mjs`, `a_select_search_blur_keeps_the_windows_ignorekeys.test.mjs` (the popups of the browser window); node `juggler/tests/request_gc_releases_the_memory_of_the_browser.test.mjs` (`Heap.collectGarbage`, the command of `page.requestGC()`: the collection, then `nsIMemoryReporterManager.minimizeMemoryUsage`, and the answer when the release is done); node `juggler/tests/every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs` (every registry of the parent process is back to its start once pages and contexts close; a setter for a closed page is refused), `every_announced_request_ends_once.test.mjs` (a request ends with its channel and with its page)

## What it does

Juggler is the automation protocol of the engine: the `/juggler` directory (parent and content scripts, the pipe, the screencast), driven by the wrapper. The engine gives it two things in Mozilla files: the directory in the `DIRS` of `toolkit.mozbuild`, and the id of the BrowsingContext that crashed in the notification `oop-frameloader-crashed` (the crash of an iframe's process does not close the tab). The rest is our own files, below.

## The proxy of the session (juggler/SessionRoute.js)

`newProxyInfoFor` builds the nsIProxyInfo of a proxy record once, when the proxy is set (that call throws for a record that cannot be
expressed), and the channel filter gives the same object on every request: a filter that threw would end the request DIRECT, because
necko skips a filter that throws. The info does not tell the proxy to resolve the host: the browser resolves names itself (DoH,
network/doh) and connects to the IP.

The proxy filter starts pending: channels asked before the session's proxy is decided (`Browser.setBrowserProxy` or
`Browser.setNoBrowserProxy`) wait unanswered, `EarlyProxyHold.js` holds them from command-line-startup, and `TargetRegistry.roadOfSession`
tells the parent whether the road is decided (the pingsender at exit waits for it). An http/https proxy with credentials carries a
preemptive Basic `Proxy-Authorization` for the DoH CONNECT, and an isolation key made from its credentials, so the tunnel of one context is not shared with another. Why and tests: network/doh.

## Hooks in Mozilla files

- `modules/libpref/moz.build` (pref_groups list, already-hook): Registers the 'juggler' pref group, so the juggler.* entries in StaticPrefList.yaml are built into the generated StaticPrefs headers. Pure registration.
- `toolkit/toolkit.mozbuild` (registration): `DIRS += ["/juggler"]` after the closing `]` of the `DIRS` list under `if CONFIG["ENABLE_WEBDRIVER"]`, inside the same `if`. The directory is our own code (`juggler/moz.build`). The directory comes after the telemetry marionette tests in `DIRS`; the build does not depend on the order.
- `dom/base/nsFrameLoader.cpp`, include: `#include "StealthFrameCrash.h"` in a block of ours after Mozilla's includes (registration).
- `dom/base/nsFrameLoader.cpp`, `nsFrameLoader::MaybeNotifyCrashed` (wrap of an expression): Mozilla's `os->NotifyObservers(ToSupports(this), "oop-frameloader-crashed", nullptr);` with its last argument wrapped, `StealthCrashedContextScope(aBrowsingContext, nullptr)`. The scope (`dom/base/StealthFrameCrash.h`) is a temporary holding the digits of the crashed context's id in its own buffer (built by `StealthCrashedContextData`, which stays) and converting to `const char16_t*`; it gives back the argument Mozilla passes (`nullptr`) when the BrowsingContext is null (a frameloader that failed to build). The buffer lives to the end of the full expression, i.e. through the synchronous notification. An out-of-process iframe's BrowserParent has the tab's owner element, so the notification's frameloader is the tab's for the crash of an iframe too, and without the id TargetRegistry.js would close the tab for it; with the id it tells the two apart.

## The popups of the browser window

Juggler closes no popup of the browser window (`TargetRegistry.ensureContextMenuClosed` and its callers are gone): the door of the mouse and of the wheel does the rollup of an open popup, as the platform's own window procedure does (folder automation/input). `PageHandler` takes an event id 0 from the door as "nothing was sent": a press the door consumed is answered `{}` at once, with no gesture watcher, no landing wait and no ack wait, the release that follows is still sent and awaited, and a wheel the door consumes (`jugglerRollupForWheel`) is not sent. Tests (node): `juggler/tests/a_press_the_door_consumed_is_answered_at_once.test.mjs`, `a_wheel_a_popup_consumed_is_not_sent.test.mjs`, `a_menu_closes_on_the_press_never_on_the_release_or_a_move.test.mjs`, `a_select_search_blur_keeps_the_windows_ignorekeys.test.mjs`.

## What a page and a context own

A page owns its network: `PageNetwork.forPageTarget` puts the page network's teardown in the page target's `_eventListeners`, so `PageTarget.dispose` ends it with the rest of the page. Every request of the page that has not ended ends then (a request held by interception is first cancelled with `NS_BINDING_ABORTED`, as the engine cancels the channels of a tab it closes), the stored response bodies go, and the target no longer carries its page network.

A request ends with its channel: the engine's `http-on-stop-request` (sent for every HTTP channel after its listener's `OnStopRequest`) ends the request keyed by that channel, and the one that expected that channel as its redirect, whether or not the listener's stop reached Juggler. A request whose redirect is under way does not end with the channel it leaves: its end is the redirect target's. The end is said once.

An ended request holds neither its page nor a channel. The engine may keep the request object as the listener of a channel that is still running: its channels are then told apart by their ids (a channel that is not HTTP, the one a redirect out of HTTP arrives on, by having none), so that channel still reaches the listener it inherited and any other channel is dropped.

A closed page refuses what would write its state again: `setInitScripts`, `addBinding`, `setInterceptFileChooserDialog` and a command that would make a new endpoint of its `ContentMux` throw instead of re-creating a key for a page that is gone. A context that set `ignoreHTTPSErrors` undoes it on the engine's certificate service for its container when it is destroyed.

Tests (node, no browser): `juggler/tests/every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs` (one real TargetRegistry and NetworkObserver on the engine fakes of `juggler/tests/_engine.mjs`: three contexts, a page each, held, in-flight and completed requests, then every page and context closed; every registry is back to its starting size), `every_announced_request_ends_once.test.mjs`.

## One process per site (Fission)

A page is held by one content process per fragment root: the document of the top, and every frame whose parent is in
another process. The parent reaches them through `ContentMux.js`: one channel per root, the commands routed by
`ROUTES` (by execution context, by frame, by the parent of a frame, to the main root, or to every root), what comes
back fanned in with the root it came from. `FrameLifecycle.js` is the parent's record of the frames of a page (one
`Page.frameAttached` / `frameDetached` per frame, the gate of the frame events). `FrameNavigations.js` keeps the navigations of the frames of a page across the roots that hold them. A crash of an iframe's process leaves
the tab (`TargetRegistry.js`, with the data of the notification above).

The `load` of a frame waits behind a barrier to the processes below it. The frames of a page in other processes are
relayed by those processes and the `load` by its own, and the channels are not ordered, so `PageHandler` asks one frame of
each process below the frame (not the frame's own, whose events arrive in order on its channel) for a `barrier`
(`ContentMux` routes it by frame, and retries it when the root is gone). The root answers it at once with nothing,
after what it had queued, so the first documents and commits it said before their `load` have arrived when every answer
has. No time is waited for: an answer, a refusal (the root, the frame or the actor is gone) or the end of the frame
ends the wait. What the frame says after its `load` waits behind it, in order, and a `load` that went through its barrier
does not wait twice.

`navigationcommitted` carries `newDocument`. It is true for a document that a navigation made, or the cache gave back:
the frames below the frame are the old document's, the workers of those frames end first, then the commit is told, and the
frames that attached while the new document was loaded (held back) are announced. It is false for a document the frame is
said to have already (`FrameNavigations.onFrameKnown`: a page the client attaches to as it is): it takes no frame away
and releases none. A commit that says nothing is a new document. The client is not told the flag.

A frame whose navigation is in flight owes its `Page.ready` to the commit of its document: the parent hears `pageReady`
and the main frame's commit as two tasks, and a document still loading (a popup that opens an address) can say `pageReady`
first. The ready leaves right after the next commit of the frame, or after the end of the navigation if it ends without
one, or when the frame goes; once, whatever ends the navigation, and never after the page closed.

Tests (node, no browser): `juggler/tests/content_mux.test.mjs`, `content_mux_frame_routes.test.mjs`,
`fragment_root_agents.test.mjs`, `fragment_root_frames.test.mjs`, `frame_lifecycle.test.mjs`,
`frame_lifecycle_reannounce.test.mjs`, `page_handler_frame_gate.test.mjs`,
`page_handler_wires_the_frame_lifecycle.test.mjs`, `oop_frame_element.test.mjs`, `oop_frame_geometry.test.mjs`,
`crashed_iframe_keeps_the_tab.test.mjs`; the barrier, the flag and the ready debt: `oop_frame_load_waits_for_the_barrier.test.mjs`,
`oop_frame_commit_comes_before_the_load_above_it.test.mjs`, `oop_frame_first_document_comes_before_the_load_above_it.test.mjs`,
`a_commit_that_is_not_a_new_document_ends_no_worker.test.mjs`, `a_commit_that_is_not_a_new_document_releases_no_frame.test.mjs`,
`the_ready_of_a_page_waits_for_the_document_in_flight.test.mjs`, `the_ready_a_page_owes_is_told_once_whatever_ends_its_navigation.test.mjs`,
`a_navigation_cut_from_either_side_ends_and_pays_the_ready_once.test.mjs`. Run: `node --test juggler/tests/*.test.mjs`.

## Our own files

- `dom/base/StealthFrameCrash.h`
- `juggler/ChannelEventSink.sys.mjs`
- `juggler/ContentMux.js`
- `juggler/FrameLifecycle.js`
- `juggler/FrameNavigations.js`
- `juggler/Helper.js`
- `juggler/JugglerFrameParent.jsm`
- `juggler/JugglerFrameParent.sys.mjs`
- `juggler/NetworkObserver.js`
- `juggler/SessionRoute.js`
- `juggler/SimpleChannel.js`
- `juggler/StealthCursor.js`
- `juggler/TargetRegistry.js`
- `juggler/components/Juggler.js`
- `juggler/components/components.conf`
- `juggler/components/moz.build`
- `juggler/content/FrameTree.js`
- `juggler/content/JugglerFrameChild.jsm`
- `juggler/content/JugglerFrameChild.sys.mjs`
- `juggler/content/PageAgent.js`
- `juggler/content/Runtime.js`
- `juggler/content/WorkerMain.js`
- `juggler/content/hidden-scrollbars.css`
- `juggler/content/main.js`
- `juggler/moz.build`
- `juggler/pipe/StealthJugglerGate.cpp`
- `juggler/pipe/StealthJugglerGate.h`
- `juggler/pipe/components.conf`
- `juggler/pipe/moz.build`
- `juggler/pipe/nsIRemoteDebuggingPipe.idl`
- `juggler/pipe/nsRemoteDebuggingPipe.cpp`
- `juggler/pipe/nsRemoteDebuggingPipe.h`
- `juggler/protocol/BrowserHandler.js`
- `juggler/protocol/Dispatcher.js`
- `juggler/protocol/PageHandler.js`
- `juggler/protocol/PrimitiveTypes.js`
- `juggler/protocol/Protocol.js`
- `juggler/screencast/components.conf`
- `juggler/screencast/moz.build`
- `juggler/screencast/nsIScreencastService.idl`
- `juggler/screencast/nsScreencastService.cpp`
- `juggler/screencast/nsScreencastService.h`
- `juggler/tests/_content_main.mjs`
- `juggler/tests/_engine.mjs`
- `juggler/tests/a_menu_closes_on_the_press_never_on_the_release_or_a_move.test.mjs`
- `juggler/tests/a_press_the_door_consumed_is_answered_at_once.test.mjs`
- `juggler/tests/a_select_search_blur_keeps_the_windows_ignorekeys.test.mjs`
- `juggler/tests/a_wheel_a_popup_consumed_is_not_sent.test.mjs`
- `juggler/tests/bfcache_for_each_root.test.mjs`
- `juggler/tests/bfcache_reattach.test.mjs`
- `juggler/tests/caller_world.test.mjs`
- `juggler/tests/content_mux.test.mjs`
- `juggler/tests/content_mux_frame_routes.test.mjs`
- `juggler/tests/content_mux_retry.test.mjs`
- `juggler/tests/content_mux_roots_end.test.mjs`
- `juggler/tests/content_root_skips_settings_it_does_not_apply.test.mjs`
- `juggler/tests/context_ends_leaves_no_process.test.mjs`
- `juggler/tests/cookies_are_set_as_asked_or_refused.test.mjs`
- `juggler/tests/crashed_iframe_keeps_the_tab.test.mjs`
- `juggler/tests/crashed_tab_is_closed.test.mjs`
- `juggler/tests/describe_node_too_deep.test.mjs`
- `juggler/tests/dispose_leaves_nothing_of_the_documents.test.mjs`
- `juggler/tests/docshell_settings_follow_every_local_docshell.test.mjs`
- `juggler/tests/download_complete_follows_the_idl.test.mjs`
- `juggler/tests/every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs`
- `juggler/tests/explicit_size_flag_is_free.test.mjs`
- `juggler/tests/fission_3_review.test.mjs`
- `juggler/tests/fragment_root_agents.test.mjs`
- `juggler/tests/fragment_root_frames.test.mjs`
- `juggler/tests/frame_lifecycle.test.mjs`
- `juggler/tests/frame_lifecycle_reannounce.test.mjs`
- `juggler/tests/frame_navigations.test.mjs`
- `juggler/tests/frame_tree.test.mjs`
- `juggler/tests/frame_tree_fanout_needs_a_window.test.mjs`
- `juggler/tests/fullscreen_releases_the_viewport.test.mjs`
- `juggler/tests/geolocation_reaches_every_root.test.mjs`
- `juggler/tests/held_requests_end_with_their_request.test.mjs`
- `juggler/tests/input_review_findings.test.mjs`
- `juggler/tests/input_waits_are_bounded.test.mjs`
- `juggler/tests/javascript_disabled_is_the_parents.test.mjs`
- `juggler/tests/keys_go_to_the_focused_root.test.mjs`
- `juggler/tests/media_feature_refusals_name_the_knob.test.mjs`
- `juggler/tests/mouse_ack_comes_from_any_root.test.mjs`
- `juggler/tests/navigation_abort.test.mjs`
- `juggler/tests/navigation_refused_before_a_channel.test.mjs`
- `juggler/tests/not_a_chrome_package.test.mjs`
- `juggler/tests/oop_frame_element.test.mjs`
- `juggler/tests/oop_frame_geometry.test.mjs`
- `juggler/tests/page_handler_frame_gate.test.mjs`
- `juggler/tests/page_handler_wires_the_frame_lifecycle.test.mjs`
- `juggler/tests/page_target_location_filter.test.mjs`
- `juggler/tests/request_body_is_always_read.test.mjs`
- `juggler/tests/request_gc_releases_the_memory_of_the_browser.test.mjs`
- `juggler/tests/response_bodies_follow_the_navigation.test.mjs`
- `juggler/tests/response_tells_its_security_and_service_worker.test.mjs`
- `juggler/tests/review_findings_workers.test.mjs`
- `juggler/tests/runtime_debugger_module_url.test.mjs`
- `juggler/tests/runtime_ids_are_unique_per_session.test.mjs`
- `juggler/tests/screenshot_releases_its_canvas.test.mjs`
- `juggler/tests/screenshot_retry_is_bounded.test.mjs`
- `juggler/tests/scroll_into_view_if_needed_works.test.mjs`
- `juggler/tests/shared_cookies_leave_with_their_owner.test.mjs`
- `juggler/tests/simple_channel.test.mjs`
- `juggler/tests/websocket_listener_follows_the_idl.test.mjs`
- `juggler/tests/wheel_waits_for_its_delivery.test.mjs`
- `juggler/tests/worker_debugger_manager_is_a_service.test.mjs`
- `juggler/tests/worker_ends_with_its_frame.test.mjs`
- `juggler/tests/worker_follows_the_document_in_the_cache.test.mjs`
