# fingerprint/locale-time/accept-language

Category: other, spoof
Prefs: intl.accept_languages
Test: wrapper:tests/test_accept_language_on_the_wire_e2e.py::test_every_request_of_a_session_carries_the_retail_accept_language (the raw
header on a local socket, every request kind), wrapper:tests/test_context_locale_e2e.py (the locale of a context), gtests
`StealthAcceptLanguageOfALoadWithNoContext.*`

## What it does

The `Accept-Language` of a request whose BrowsingContext has a `languageOverride`, and of a request that has no BrowsingContext.

The override is a language LIST, not one tag (`navigator.languages` is split from it). Sent as it is it would go out raw, with spaces and no
q-values, while requests without a BrowsingContext send the prepared form: two headers in one session, and only the second is what Firefox
sends. The override goes through `rust_prepare_accept_languages`, the function `intl.accept_languages` goes through, so a list sends what
Firefox sends for it. An override that prepares to nothing sets no header.

The request of a service worker or of a shared worker, the script of a service worker and the request a closing page leaves behind have no
BrowsingContext. Their header carries the language of the userContextId of the request, as `stealthfox.language.containers` declares it,
whether or not a page of that context is alive. A context with no entry, and a request of the system, of an expanded principal or with no
principal, keep Mozilla's value; a null principal is read as a web one.

## Hooks in Mozilla files

- `netwerk/protocol/http/HttpBaseChannel.cpp`: an include, and in `Init` the argument of Mozilla's `AddStandardRequestHeaders`,
  `StealthAcceptLanguageOfALoad(!!browsingContext, mLoadInfo, languageOverride)`: the value every request's header is made of, so
  `nsHttpHandler` is as Mozilla wrote it and the header keeps its place on the wire. The gtests and the wire e2e go red without it.
- `netwerk/test/gtest/stealth.build`: the gtest.

## Our own files

- `netwerk/protocol/http/StealthLoadLanguage.h` (the request with no BrowsingContext, and the preparation: it calls
  `rust_prepare_accept_languages`, the function Mozilla's `PrepareAcceptLanguages` calls)
- `netwerk/test/gtest/TestStealthAcceptLanguageOfALoadWithNoContext.cpp`

No copy of Mozilla code.

## Shape

chosen: hooks=2 files=1 removed=1 conflicts=0; wrap the language preparation in nsHttpHandler.cpp and the argument in HttpBaseChannel.cpp: hooks=4 files=2 removed=2 conflicts=0; why the header's language is an argument that HttpBaseChannel::Init passes to nsHttpHandler::AddStandardRequestHeaders, so one hook on that argument is enough.

The other shape also edits netwerk/protocol/http/nsHttpHandler.cpp (an include and a wrap inside nsHttpHandler::AddStandardRequestHeaders)
and keeps a copy of its PrepareAcceptLanguages. Preparing the list in our function calls rust_prepare_accept_languages, the call Firefox's
own function makes, and nsHttpHandler.cpp stays as Mozilla ships it.
