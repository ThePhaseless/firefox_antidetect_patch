# automation/juggler

Category: build
Prefs: none read directly
Test: wrapper:tests/test_fission_iframe_crash_e2e.py::test_the_crash_of_an_iframe_s_process_leaves_the_tab and ::test_the_crash_of_the_tab_s_process_is_told_and_closes_the_tab; node `juggler/tests/crashed_iframe_keeps_the_tab.test.mjs`; every wrapper e2e for the `/juggler` directory (without it the engine has no automation: all red); node `juggler/tests/a_press_the_door_consumed_is_answered_at_once.test.mjs`, `a_wheel_a_popup_consumed_is_not_sent.test.mjs`, `a_menu_closes_on_the_press_never_on_the_release_or_a_move.test.mjs`, `a_select_search_blur_keeps_the_windows_ignorekeys.test.mjs` (the popups of the browser window); node `juggler/tests/request_gc_releases_the_memory_of_the_browser.test.mjs` (`Heap.collectGarbage`, the command of `page.requestGC()`: the collection, then `nsIMemoryReporterManager.minimizeMemoryUsage`, and the answer when the release is done); node `juggler/tests/every_registry_is_back_to_its_start_when_pages_and_contexts_close.test.mjs` (every registry of the parent process is back to its start once pages and contexts close; a setter for a closed page is refused), `every_announced_request_ends_once.test.mjs` (a request ends with its channel and with its page); node `juggler/tests/response_bodies_are_held_on_disk_not_in_the_js_heap.test.mjs` (after 90 MiB of bodies in one page the JS memory of the parent holds only the entries), `a_response_body_read_from_disk_is_the_body_that_was_held.test.mjs` (the answer of `Network.getResponseBody` is the same, byte for byte, for identity, gzip, br, fulfilled, intercepted and service-worker responses and for every eviction), `a_response_over_the_cap_is_neither_held_nor_joined.test.mjs` (a response over the cap of one response is neither held while it arrives nor joined at its end and is answered as evicted; exactly the cap is kept), `a_body_the_disk_refused_is_evicted_never_an_error.test.mjs` (a body whose copy was refused, removed or lost is answered as evicted, never as an error or an empty body), `the_bytes_reach_the_page_before_and_whatever_the_disk_does.test.mjs` (every byte reaches the page's listener in order whatever the disk does, and the request ends), `response_bodies_on_disk_are_removed_with_their_page_at_start_and_at_quit.test.mjs` (where the files are, and that they go with an eviction, with a request that ends without storing its body, with the page, at the start of Juggler's network and at quit-application); gtest `StealthJugglerBodyTee.*` (netwerk/test/gtest/TestJugglerBodyTee.cpp: the body is written on the queue in blocks of 1 MiB, never on the thread that gives the bytes: a marker on the queue reads the file after each piece of 32 KiB, not there up to the 31st piece, then 1, 2 and 3 MiB at the 32nd, the 64th and the 96th, each time the first bytes of the body, half a block more written only by `finish()`; the chunks reach the listener equal and the file in order through one serial queue, more than 3 MiB with the order between the blocks; `finish()` settles on the queue after the file is closed; `giveUp()` stops the writes and the file goes on the queue, after more than 1 MiB written and with no write after it); gtest `StealthScreencastPace.*` (juggler/screencast/gtest/TestStealthScreencastPace.cpp: the rate of a screencast, below); node `juggler/tests/a_response_chunk_goes_to_the_tee_as_the_channel_gave_it.test.mjs` (the stream of the channel goes to the tee as it is and the parent reads none of it; over the cap it goes straight to the listener; a tee that fails before the listener still delivers the chunk and the body is evicted; a listener that throws gets the chunk once)

## What it does

Juggler is the automation protocol of the engine: the `/juggler` directory (parent and content scripts, the pipe, the
screencast), driven by the wrapper. The engine gives it one thing in Mozilla files: the directory in the `DIRS` of
`toolkit.mozbuild`. The rest is our own files, below.

A process that crashes is told by Firefox's `FrameCrashedEvent` (`oop-browser-crashed` and `oop-browser-buildid-mismatch`
on the tab's browser element): with `isTopFrame` the page is told and the tab closes; without it the frame of
`browsingContextId` crashed and the tab stays (`TargetRegistry.js`).

`components/Juggler.js` registers the content actors only when the browser is started with `--juggler-pipe`.

`Page.getContentSecurityPolicy` answers the policy in force for the document of a frame, as `document.cspJSON` gives it.
Juggler lifts no policy of a page: the client's own tags are written past it from the utility world, by the wrapper
(`bypass_csp`). Test: wrapper e2e `tests/test_bypass_csp_e2e.py`; core e2e `invisible_core/tests/test_the_engine_answers_the_policy_of_a_frame.py`.

Juggler runs the client's scripts through the debugger (`Debugger.Object.executeInGlobal`, `executeInGlobalWithBindings`,
juggler/content/Runtime.js, the pages' and the workers' alike). Every call passes `url: 'eval code'`, the name of ordinary eval
code: without a url the engine names the code "debugger eval code", and a page reads the name in `Error.stack`. A
`//# sourceURL` of the client's script still wins, and the developer tools console keeps Mozilla's name. Test: node
`juggler/tests/juggler_evaluates_only_with_the_url_of_eval_code.test.mjs`; wrapper e2e
`tests/test_the_evaluated_code_has_no_debugger_name_e2e.py`.

## The proxy of the session (juggler/SessionRoute.js)

`newProxyInfoFor` builds the nsIProxyInfo of a proxy record once, when the proxy is set (that call throws for a record that cannot be
expressed), and the channel filter gives the same object on every request: a filter that threw would end the request DIRECT, because
necko skips a filter that throws. For a SOCKS record the info carries `TRANSPARENT_PROXY_RESOLVES_HOST`
exactly when the engine says the name goes to the proxy (`nsIJugglerExitReflex`, the rule of `StealthRouteFor`); an http or
https proxy gets the name in the CONNECT. Otherwise the browser resolves names itself (DoH, network/doh).

The proxy filter starts pending: channels asked before the session's proxy is decided (`Browser.setBrowserProxy` or
`Browser.setNoBrowserProxy`) wait unanswered, `EarlyProxyHold.js` holds them from command-line-startup, and `TargetRegistry.roadOfSession`
tells the parent whether the road is decided (the pingsender at exit waits for it). The proxy info of the DoH server of an http/https proxy with credentials carries a
preemptive Basic `Proxy-Authorization` for the DoH CONNECT (the proxy info of a page holds none), and both carry an isolation key made from its credentials, so the tunnel of one context is not shared with another. Why and tests: network/doh.

## Hooks in Mozilla files

- `toolkit/toolkit.mozbuild` (registration): `DIRS += ["/juggler"]` after the closing `]` of the `DIRS` list under
  `if CONFIG["ENABLE_WEBDRIVER"]`, inside the same `if`. Without it the engine has no automation and every wrapper e2e is red.

## The popups of the browser window

Juggler closes no popup of the browser window: the door of the mouse and of the wheel does the rollup of an open popup, as the platform's own window procedure does (folder automation/input). `PageHandler` takes an event id 0 from the door as "nothing was sent": a press the door consumed is answered `{}` at once, with no gesture watcher, no landing wait and no ack wait, the release that follows is still sent and awaited, and a wheel the door consumes (`jugglerRollupForWheel`) is not sent. A release waits for the ack of the press that arrived before it, never for a press that waits behind it: the press makes its record (promise, settle, rollup watch) on arrival, in order, before any await, the release takes the record of the press that arrived before it and detaches it, and every end of the press settles its own record; so a double click sent at once never stands still at the gate. Keys, insertText and the wheel wait for nothing written by a later event. An input command reads the page when its event is born, after the gate (`await ticket.due()`), never when the command arrives: the key makes its processor, window, page id and KeyboardEvent after its instant, so a keyup held beyond a navigation reaches the live document, and the mouse and the wheel read the geometry of the page (`_pagePixels`) after theirs. Tests (node): `juggler/tests/a_press_the_door_consumed_is_answered_at_once.test.mjs`, `a_wheel_a_popup_consumed_is_not_sent.test.mjs`, `a_menu_closes_on_the_press_never_on_the_release_or_a_move.test.mjs`, `a_select_search_blur_keeps_the_windows_ignorekeys.test.mjs`, `a_release_waits_for_its_own_press_never_for_one_that_waits_behind_it.test.mjs`, `a_key_held_at_the_gate_is_made_for_the_document_that_is_alive_when_it_is_born.test.mjs`, `a_mouse_event_and_a_wheel_held_at_the_gate_read_the_page_when_they_are_born.test.mjs`.

The birth of a key and of inserted text is decided in the parent, where the mouse's and the wheel's are:
`PageHandler._keyBirth` asks the door of the browser window of the page that gets it (`windowUtils.jugglerKeyBirth`,
automation/input) right before the command is sent to the content process, after its root is known, and the ticks the
door answers go with the command (`born`), which the content process declares (`setNextKeyBirth`) and never computes. One
`StrokeBirth` gate per page, in the parent, holds the order of arrival of every input command of the page; one order of
births per window holds keys, mouse and wheel together. Test (node):
`juggler/tests/a_key_is_born_in_the_parent_right_before_it_is_sent.test.mjs`.

## What a page and a context own

A page owns its network: `PageNetwork.forPageTarget` puts the page network's teardown in the page target's `_eventListeners`, so `PageTarget.dispose` ends it with the rest of the page. Every request of the page that has not ended ends then (a request held by interception is first cancelled with `NS_BINDING_ABORTED`, as the engine cancels the channels of a tab it closes), the stored response bodies go, and the target no longer carries its page network.

The bodies of the responses are files in the profile, not strings in the heap of the parent process: `<local profile dir>/juggler-bodies/<page id>/<request id>`, outside cache2 and storage/ (`NetworkObserver.js`, `BodyFile`). The bytes go to the page's listener first and the copy for the client is queued after them; nothing the page receives waits for the disk. The copy is taken by Mozilla's synchronous tee (`nsStreamListenerTee::Init`), which hands the sink each read of the listener on the thread that reads; the sink only appends it to a buffer, with room for a whole block made once when the buffer passes 64 KiB, and hands the buffer, moved, to one serial background queue once per block of 1 MiB and once at the end of the body; the file is opened and written on that queue only (`juggler/bodytee`, `JugglerBodySink`). A response over the cap of one response is neither held while it arrives nor joined at its end: its file is deleted and only its length is counted. A body the disk refused or lost (a write, a folder, a file removed from outside, a copy that could not be started) is answered by `Network.getResponseBody` as `{base64body: '', evicted: true}`, never as an error or an empty body. An evicted entry loses its file; the folder of a page goes with the page once its writes have settled; the root `juggler-bodies` is removed when Juggler's network starts (the leftovers of a run that crashed) and at `quit-application`.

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
the tab (`TargetRegistry.js`, from the `FrameCrashedEvent` above).

A root that changes process leaves a process behind, and that one is still heard until it has answered the last
question it was asked, or its actor is destroyed (`SimpleChannel.letPeerLeave`). Whatever had arrived from it while it
was the bound one is handled whole, in its place; of what it says after it was replaced only the commits of documents
(`frameDocumentInserted`, `frameDocumentRestored`) are handled, and an acknowledgement is never its answer. While it
has not yet told the document of its window (the initial about:blank is not waited for), what the next process says
waits: its events, requests and answers are handled after that document is told, or when the process that owes it is
gone. The next process gets its commands at once and no time is waited for; a process that never says its document
holds the next one until Firefox destroys it. Tests:
`juggler/tests/what_the_process_a_root_left_had_said_is_still_heard.test.mjs`, among them "the document of the process
replaced is told before the one of the next, that came first", "a process replaced that has told its document is not
waited for, though it never answers" and "an acknowledgement of the process replaced is not its answer to the last
question".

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

The two navigation notifications of a frame's docshell (`juggler-navigation-started-renderer` and
`juggler-navigation-failed-renderer`) carry a bare `nsISupports` (`nsDocLoader::GetAsSupports`), and `FrameTree.js` asks it
for `nsIDocShell` before it reads a member of it. Its wrapper has no `browsingContext` until something has asked for the
interface: unasked, the frame is not found, its document is committed with no navigation, and the client keeps the frame's
old address. Test: node `juggler/tests/navigation_subject_is_asked_for_its_docshell.test.mjs`.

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

A load of the top (`Page.navigate`, `goBack`, `goForward`, `reload`) issued while the tab is changing process for the
navigation before it would reach the browsing context being replaced and end with `NS_BINDING_ABORTED`. It waits for the
end of the change (`SwitchGate`, `TargetRegistry.js`: `prepareToChangeRemoteness` to `DidChangeBrowserRemoteness`); with no
change in flight it does not wait. A change that fails (the new process does not start) holds it until the navigation that
asked for the change ends; a closed page or a crashed process releases it. No time is waited for. Test:
`a_load_waits_for_the_change_of_process_in_flight.test.mjs`.

## Closed shadow roots in the client's world

The engine's `shadowRoot` getter is Mozilla's and is the only one: null on a closed root, for every caller. The one
world that reads closed roots, the client's isolated world (the `Cu.Sandbox` of a frame), asks for them by name:
`openOrClosedShadowRoot(element)` for one element, and `closedShadowRoots()`, a Map of host to root of the document's
closed roots, for a walk: one question per walk, nothing per element. Chrome answers, less the browser's own widgets
(video controls and the like). Limit: the Map holds the roots connected in this window's document; for a host that is
detached, or in another window's document, ask `openOrClosedShadowRoot(element)`. The two are added once, right before
the client's first code in the world (`installClosedShadowRoots`, run by `ExecutionContext._completeWorld`), never at
the document's birth: a page reads the time between the response and `DOMContentLoaded`. The empty init script by which
a client declares a world is not run. Nothing is defined on an object of a window and no name of the window is read when
they are added: an expando on `Element.prototype` made `Element` come before `Location` in the page's
`Object.getOwnPropertyNames(window)`, and every `.shadowRoot` of a walk paid for it. Source:
`CLOSED_SHADOW_ROOTS_SOURCE` in `juggler/content/FrameTree.js`. Tests (node): `juggler/tests/caller_world.test.mjs`,
among them "nothing runs at the birth of an isolated world, not even the empty init script that declares it", "the first
code of the client finds the closed shadow roots, added once", "the isolated world is born without reading a name of the
window or touching its prototypes", "one element: an open root natively, a closed one through chrome, never the
browser's own widget" and "a walk: the closed roots of the document by host, without the open ones and the widgets".

## The rate of a screencast (juggler/screencast)

`nsScreencastService.cpp` hands over each frame it captures at the rate the caller asked, and repeats the last one when the
capture is silent, so a window that does not change is still answered. The silence that makes a repetition is
`HeartbeatAgeMs` (`ScreencastPace.h`): 250 ms, or two periods of the rate when they are longer, read at a tick of 100 ms. A
capture comes a little later than its period, so a repetition after one period would be one frame more than the rate asked.
Tests (gtest, no clock of the machine): `StealthScreencastPace.ARateIsNeverExceededWhenTheCaptureComesALittleLate`,
`StealthScreencastPace.AQuietWindowIsRepeatedWithinTwoPeriodsAndATick`.

## Our own files

- `juggler/ChannelEventSink.sys.mjs`
- `juggler/ContentMux.js`
- `juggler/EarlyProxyHold.js`
- `juggler/FrameLifecycle.js`
- `juggler/FrameNavigations.js`
- `juggler/GoneContexts.js`
- `juggler/Helper.js`
- `juggler/JugglerFrameParent.sys.mjs`
- `juggler/NetworkObserver.js`
- `juggler/PersonaLive.js`
- `juggler/Say.js`
- `juggler/SessionRoute.js`
- `juggler/SimpleChannel.js`
- `juggler/StealthAtoms.sys.mjs`
- `juggler/StealthCursor.js`
- `juggler/StealthFirstPage.sys.mjs`
- `juggler/StrokeBirth.js`
- `juggler/TargetRegistry.js`
- `juggler/Trace.js`
- `juggler/TrrPrefs.js`
- `juggler/bodytee/components.conf`
- `juggler/bodytee/moz.build`
- `juggler/bodytee/nsIJugglerBodyTee.idl`
- `juggler/bodytee/nsJugglerBodyTee.cpp`
- `juggler/bodytee/nsJugglerBodyTee.h`
- `juggler/components/Juggler.js`
- `juggler/components/components.conf`
- `juggler/components/moz.build`
- `juggler/content/FrameTree.js`
- `juggler/content/JugglerFrameChild.sys.mjs`
- `juggler/content/PageAgent.js`
- `juggler/content/Runtime.js`
- `juggler/content/WorkerMain.js`
- `juggler/content/hidden-scrollbars.css`
- `juggler/content/main.js`
- `juggler/exitreflex/components.conf`
- `juggler/exitreflex/moz.build`
- `juggler/exitreflex/nsIJugglerExitReflex.idl`
- `juggler/exitreflex/nsJugglerExitReflex.cpp`
- `juggler/exitreflex/nsJugglerExitReflex.h`
- `juggler/framename/JugglerFrameNameTeller.h`
- `juggler/framename/components.conf`
- `juggler/framename/gtest/TestStealthJugglerFrameName.cpp`
- `juggler/framename/gtest/moz.build`
- `juggler/framename/moz.build`
- `juggler/framename/nsIJugglerFrameName.idl`
- `juggler/framename/nsJugglerFrameName.cpp`
- `juggler/framename/nsJugglerFrameName.h`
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
- `juggler/screencast/ScreencastPace.h`
- `juggler/screencast/components.conf`
- `juggler/screencast/gtest/TestStealthScreencastPace.cpp`
- `juggler/screencast/gtest/moz.build`
- `juggler/screencast/moz.build`
- `juggler/screencast/nsIScreencastService.idl`
- `juggler/screencast/nsScreencastService.cpp`
- `juggler/screencast/nsScreencastService.h`
- `juggler/scroll/components.conf`
- `juggler/scroll/moz.build`
- `juggler/scroll/nsIJugglerScroll.idl`
- `juggler/scroll/nsJugglerScroll.cpp`
- `juggler/scroll/nsJugglerScroll.h`
- `juggler/tests/`: the node tests and their engine fakes.
- `netwerk/test/gtest/TestJugglerBodyTee.cpp`

## Shape

chosen: hooks=1 files=1 removed=0 conflicts=0; frame crash told by a hook in the frame loader: hooks=3 files=2 removed=1 conflicts=0; why Firefox already fires an event that says which frame crashed, so the hook adds nothing.

The other shape keeps the `DIRS` line in `toolkit/toolkit.mozbuild` and adds, in `dom/base/nsFrameLoader.cpp`, an include and a wrapped argument of the `oop-frameloader-crashed` notification.
Right after that notification the same function fires `FrameCrashedEvent` on the tab's browser element, with `browsingContextId` and `isTopFrame`, which `TargetRegistry.js` listens to.
The `DIRS` line itself has no cheaper place: without it the build does not enter `/juggler`.
