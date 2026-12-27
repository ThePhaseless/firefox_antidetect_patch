# automation/downloads

Category: juggler
Prefs: none read directly
Test: juggler/tests/download_complete_follows_the_idl.test.mjs; juggler/tests/the_download_interceptor_is_the_service_the_engine_asks_for.test.mjs; end to end in the wrapper (tests/test_download_is_intercepted_e2e.py)

## What it does

Juggler (juggler/TargetRegistry.js) owns the downloads its client asked for
(Browser.setDownloadOptions). In nsExternalAppHandler::OnStartRequest, before
SetUpTempFile, StealthDownloadIntercept asks it. When it takes the download,
the saver writes straight to the file it chose, with no nsITransfer and no
downloads UI, and exactly one onDownloadComplete follows (from OnSaveComplete
or Cancel; the error name is empty on success). With no interceptor, or one that
declines or throws, Firefox behaves as stock.

Juggler registers the interceptor at startup as the XPCOM service
`@mozilla.org/juggler/download-interceptor;1`; StealthDownloadIntercept asks for that
service each time. With no registration the request for the service fails and Firefox
behaves as stock. No Mozilla interface changes.

## Our files

- `uriloader/exthandler/StealthDownloadInterceptor.idl`: nsIDownloadInterceptor
  (interceptDownloadRequest, onDownloadComplete).
- `uriloader/exthandler/StealthDownloadIntercept.h/.cpp`: Start, Complete, the
  saver setup and the lookup of the interceptor service.

## Copies of Mozilla code

Both are in StealthDownloadIntercept.cpp and declared in the mirror ledger:

- `download-saver-setup`: the saver setup of nsExternalAppHandler::SetUpTempFile.
- `download-channel-prep`: the channel preparation OnStartRequest does after
  SetUpTempFile (download flag, data: URI allowance).

## Hooks in Mozilla files

- `uriloader/exthandler/moz.build`: the IDL and the .cpp.
- `nsExternalHelperAppService.cpp`: the include; `Start` in OnStartRequest, after
  the early returns (spam, forbidden download, content process), because it reads
  mSourceUrl and mBrowsingContext which the function sets up above; `Complete` at
  the end of OnSaveComplete and of Cancel.
- `nsExternalHelperAppService.h`: `mStealthIntercepted` and a friend declaration in
  nsExternalAppHandler.

## Tests

`tests/test_download_is_intercepted_e2e.py` in the wrapper:

- Start and the OnSaveComplete hook: a clicked download and a navigation that
  ends in a download are reported and saved.
- The Cancel hook: a canceled download reports once, as canceled.
- Negative control: a context without download options gets no event and
  Firefox handles the file.

`juggler/tests/download_complete_follows_the_idl.test.mjs`: onDownloadComplete
takes the arguments the IDL gives.

`juggler/tests/the_download_interceptor_is_the_service_the_engine_asks_for.test.mjs`:
the interceptor the engine asks for is the one Juggler registered.

## Shape

chosen: hooks=8 files=3 removed=0 conflicts=0; the interceptor set through a method added to nsIExternalHelperAppService: hooks=12 files=4 removed=0 conflicts=0; why an XPCOM service that our own code registers needs no change of a Mozilla interface.

The other shape also touches `uriloader/exthandler/nsIExternalHelperAppService.idl` (an include and `setDownloadInterceptor`) and adds the interceptor member and a friend declaration to `nsExternalHelperAppService` in `nsExternalHelperAppService.h`.
`Components.manager` (`nsIComponentRegistrar.registerFactory`) lets Juggler register the object under a contract id, and `StealthDownloadIntercept` asks for that service; with no registration the request fails and Firefox behaves as stock.
