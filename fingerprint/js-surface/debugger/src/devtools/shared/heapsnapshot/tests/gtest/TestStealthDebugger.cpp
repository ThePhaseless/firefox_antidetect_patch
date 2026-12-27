/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A Debugger with stealthMode set (js/src/debugger/StealthDebugger.h) tracks
// its debuggee but registers nothing in the debuggee realm: the realm shows no
// debugger. The observable is the cycle check of Debugger::addDebuggeeGlobal: a
// Debugger living in the debuggee realm that tries to debug the debugger's
// global finds a cycle only when the debuggee realm has debuggers. The control
// of every case is the same Debugger without stealthMode.

#include "DevTools.h"

#include <cstring>
#include <string>

#include "js/CharacterEncoding.h"
#include "js/CompilationAndEvaluation.h"
#include "js/ContextOptions.h"
#include "js/Conversions.h"
#include "js/Debug.h"
#include "js/Exception.h"
#include "js/GCAPI.h"
#include "js/PropertyAndElement.h"
#include "js/Realm.h"
#include "js/SourceText.h"
#include "js/Stack.h"
#include "js/Wrapper.h"
#include "jsfriendapi.h"
#include "mozilla/NullPrincipal.h"
#include "mozilla/RefPtr.h"
#include "mozilla/Utf8.h"
#include "mozilla/dom/ScriptSettings.h"
#include "nsContentUtils.h"
#include "nsIPrincipal.h"
#include "nsIXPConnect.h"
#include "xpcpublic.h"

namespace {

struct StealthDebugger : public DevTools {
  // The debugger realm and the debuggee realm: two XPConnect sandboxes, each in
  // its own compartment and zone. A wrap between realms goes through
  // WrapperFactory::Rewrap, which reads the CompartmentPrivate of both: only a
  // global XPConnect created has one.
  JS::PersistentRooted<JSObject*> mDebugger;
  JS::PersistentRooted<JSObject*> mTarget;
  // Why the last evaluation in the debugger realm gave no answer: the message
  // of the exception it threw, or what it gave instead of the int32. The
  // assertions on Attach and EvalInt print it.
  std::string mLastError;

  bool Eval(const char* aCode, JS::MutableHandle<JS::Value> aRv) {
    JS::CompileOptions options(cx);
    options.setFileAndLine("TestStealthDebugger", 1);
    JS::SourceText<mozilla::Utf8Unit> source;
    return source.init(cx, aCode, strlen(aCode),
                       JS::SourceOwnership::Borrowed) &&
           JS::Evaluate(cx, options, source, aRv);
  }

  // The pending exception of the evaluation that failed, as a string, into
  // mLastError; the exception is cleared.
  void KeepPendingException() {
    JS::Rooted<JS::Value> exn(cx);
    if (!JS_IsExceptionPending(cx) || !JS_GetPendingException(cx, &exn)) {
      mLastError = "the evaluation failed with no pending exception";
      return;
    }
    JS_ClearPendingException(cx);
    JS::Rooted<JSString*> str(cx, JS::ToString(cx, exn));
    if (!str) {
      JS_ClearPendingException(cx);
      mLastError = "the evaluation threw an exception that has no string";
      return;
    }
    JS::UniqueChars chars = JS_EncodeStringToUTF8(cx, str);
    mLastError = chars ? std::string(chars.get())
                       : std::string("the exception has no UTF-8 string");
  }

  // In the debugger realm.
  bool EvalInt(const char* aCode, int32_t* aOut) {
    JSAutoRealm ar(cx, mDebugger.get());
    JS::Rooted<JS::Value> rv(cx);
    mLastError.clear();
    if (!Eval(aCode, &rv)) {
      KeepPendingException();
      return false;
    }
    if (!rv.isInt32()) {
      mLastError = "the evaluation gave no int32";
      return false;
    }
    *aOut = rv.toInt32();
    return true;
  }

  // Both globals are sandboxes of one NullPrincipal (so each subsumes the
  // other), created from the junk scope's realm that the caller's AutoJSAPI
  // entered. The debugger's global gets a wrapper of the debuggee called
  // target, the debuggee's global a wrapper of the debugger's called
  // debuggerGlobal. The pattern of the sandbox is dom/console/Console.cpp
  // MainThreadConsoleData::GetOrCreateSandbox (:2498-2510): nsIXPConnect::
  // CreateSandbox(cx, principal, &sandbox).
  bool SetUpGlobals() {
    RefPtr<mozilla::NullPrincipal> nullPrincipal =
        mozilla::NullPrincipal::CreateWithoutOriginAttributes();
    nsIPrincipal* principal = nullPrincipal;
    nsIXPConnect* xpc = nsContentUtils::XPConnect();
    JS::Rooted<JSObject*> debugger(cx);
    JS::Rooted<JSObject*> target(cx);
    if (!xpc ||
        NS_FAILED(xpc->CreateSandbox(cx, principal, debugger.address())) ||
        NS_FAILED(xpc->CreateSandbox(cx, principal, target.address()))) {
      return false;
    }
    // CreateSandbox hands back a wrapper in the caller's realm.
    mDebugger.init(cx, js::UncheckedUnwrap(debugger));
    mTarget.init(cx, js::UncheckedUnwrap(target));
    {
      JSAutoRealm ar(cx, mTarget.get());
      JS::Rooted<JSObject*> debuggerGlobal(cx, mDebugger.get());
      if (!JS::InitRealmStandardClasses(cx) ||
          !JS_DefineDebuggerObject(cx, mTarget) ||
          !JS_WrapObject(cx, &debuggerGlobal)) {
        return false;
      }
      JS::Rooted<JS::Value> value(cx, JS::ObjectValue(*debuggerGlobal));
      if (!JS_SetProperty(cx, mTarget, "debuggerGlobal", value)) {
        return false;
      }
    }
    JSAutoRealm ar(cx, mDebugger.get());
    if (!JS::InitRealmStandardClasses(cx) ||
        !JS_DefineDebuggerObject(cx, mDebugger)) {
      return false;
    }
    JS::Rooted<JSObject*> wrappedTarget(cx, mTarget.get());
    if (!JS_WrapObject(cx, &wrappedTarget)) {
      return false;
    }
    JS::Rooted<JS::Value> value(cx, JS::ObjectValue(*wrappedTarget));
    return JS_SetProperty(cx, mDebugger, "target", value);
  }

  // In the debugger realm: a Debugger, in stealth mode or not, with the target
  // as its debuggee.
  bool Attach(bool aStealth) {
    int32_t count = 0;
    if (!EvalInt(aStealth ? "var dbg = new Debugger(); dbg.stealthMode = true;"
                              "dbg.addDebuggee(target); dbg.getDebuggees().length;"
                            : "var dbg = new Debugger();"
                              "dbg.addDebuggee(target); dbg.getDebuggees().length;",
                   &count)) {
      return false;
    }
    if (count != 1) {
      mLastError = "getDebuggees().length is " + std::to_string(count);
      return false;
    }
    return true;
  }

  // In the debuggee realm: what a Debugger of that realm finds when it tries to
  // debug the debugger's global. "no cycle" when the realm shows no debugger.
  std::string CycleProbe() {
    JSAutoRealm ar(cx, mTarget.get());
    JS::Rooted<JS::Value> rv(cx);
    if (!Eval("var probe = new Debugger(); var out = 'no cycle';"
              "try { probe.addDebuggee(debuggerGlobal); }"
              "catch (e) { out = String(e.message); }"
              "probe.removeAllDebuggees(); out;",
              &rv) ||
        !rv.isString()) {
      return "probe failed";
    }
    JS::Rooted<JSString*> str(cx, rv.toString());
    JS::UniqueChars chars = JS_EncodeStringToUTF8(cx, str);
    return chars ? std::string(chars.get()) : std::string("probe failed");
  }

  // Whether the debuggee realm is in debug mode (Realm::isDebuggee). When
  // async stacks are asked of debuggees only, the public answer for a realm
  // that did not enable them itself is that bit.
  bool TargetIsDebuggee() {
    JSAutoRealm ar(cx, mTarget.get());
    JS::ContextOptions& options = JS::ContextOptionsRef(cx);
    const JS::ContextOptions saved = options;
    options.setAsyncStack(true).setAsyncStackCaptureDebuggeeOnly(true);
    const bool isDebuggee = JS::IsAsyncStackCaptureEnabledForRealm(cx);
    JS::ContextOptionsRef(cx) = saved;
    return isDebuggee;
  }

  static bool IsCycle(const std::string& aMessage) {
    return aMessage.find("already debugging the debugger") !=
           std::string::npos;
  }

  void CollectAll() {
    JS::PrepareForFullGC(cx);
    JS::NonIncrementalGC(cx, JS::GCOptions::Normal, JS::GCReason::API);
  }
};

TEST_F(StealthDebugger, ARealmShowsNoDebuggerOnlyWhenTheDebuggerIsInStealthMode) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  ASSERT_TRUE(Attach(true)) << mLastError;
  EXPECT_EQ(CycleProbe(), "no cycle");
}

TEST_F(StealthDebugger, ARealmEntersDebugModeOnlyWithoutStealthMode) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  ASSERT_TRUE(Attach(true)) << mLastError;
  EXPECT_FALSE(TargetIsDebuggee());
  ASSERT_TRUE(Attach(false)) << mLastError;
  EXPECT_TRUE(TargetIsDebuggee());
}

TEST_F(StealthDebugger, WithoutStealthModeTheRealmShowsTheDebugger) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  ASSERT_TRUE(Attach(false)) << mLastError;
  EXPECT_TRUE(IsCycle(CycleProbe()));
}

TEST_F(StealthDebugger, RemovingTheDebuggeeLeavesNothingInEitherMode) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  for (bool stealth : {true, false}) {
    ASSERT_TRUE(Attach(stealth))
        << (stealth ? "stealth: " : "not stealth: ") << mLastError;
    int32_t count = -1;
    ASSERT_TRUE(EvalInt("dbg.removeDebuggee(target); dbg.getDebuggees().length;",
                        &count))
        << (stealth ? "stealth: " : "not stealth: ") << mLastError;
    EXPECT_EQ(count, 0);
    EXPECT_EQ(CycleProbe(), "no cycle");
  }
}

// A stealth Debugger has no entry in the debuggee realm's list, so its removal
// must erase none: without that question the erase drops the last entry, another
// Debugger's, and that one stops hearing from its debuggee.
TEST_F(StealthDebugger, RemovingAStealthDebuggeeLeavesTheRealmItsOtherDebugger) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  ASSERT_TRUE(Attach(false)) << mLastError;
  int32_t count = -1;
  ASSERT_TRUE(EvalInt(
      "var seen = 0; dbg.onDebuggerStatement = () => { seen++; };"
      "var hidden = new Debugger(); hidden.stealthMode = true;"
      "hidden.addDebuggee(target); hidden.removeDebuggee(target);"
      "hidden.getDebuggees().length;",
      &count))
      << mLastError;
  EXPECT_EQ(count, 0);
  {
    JSAutoRealm ar(cx, mTarget.get());
    JS::Rooted<JS::Value> rv(cx);
    ASSERT_TRUE(Eval("debugger;", &rv));
  }
  ASSERT_TRUE(EvalInt("seen;", &count)) << mLastError;
  EXPECT_EQ(count, 1);
}

TEST_F(StealthDebugger, ACollectedDebuggerLeavesNothingInEitherMode) {
  ASSERT_TRUE(_initialized);
  AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  ASSERT_TRUE(SetUpGlobals());
  for (bool stealth : {true, false}) {
    ASSERT_TRUE(Attach(stealth))
        << (stealth ? "stealth: " : "not stealth: ") << mLastError;
    int32_t zero = -1;
    ASSERT_TRUE(EvalInt("dbg = null; 0;", &zero));
    // The Debugger dies in the sweep of this GC while its debuggee lives:
    // Debugger::removeDebuggeeGlobal runs from the sweep.
    CollectAll();
    EXPECT_EQ(CycleProbe(), "no cycle");
  }
}

}  // namespace
