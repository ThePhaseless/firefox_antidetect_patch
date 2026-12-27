/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_StealthStackPrincipal_h
#define vm_StealthStackPrincipal_h

#include "js/Principals.h"  // JSPrincipals, JS_DropPrincipals
#include "vm/JSContext.h"   // JSRuntime::mainContextFromOwnThread

// Feature fingerprint/js-surface/stack-frames: the stack principal of a realm.
//
// The world Juggler evaluates a page's script in (a sandbox made with
// `hybridXrays`) has the page's principal, so a frame of its code is tagged
// with the page's principal when a stack is captured, and a page function that
// the sandbox calls reads the sandbox's frames in `new Error().stack`, and its
// function in `.caller`. A browser with an extension content script shows
// neither: the content script's realm has an ExpandedPrincipal that the page
// does not subsume.
//
// The stack principal of a realm is that kind of principal, kept apart from
// the realm's own (`Realm::principals()`, which still decides the wrappers, the
// Xrays and the access to the DOM). It tags the frames of the realm and stands
// for the realm when the realm reads a stack (StealthTagPrincipals and
// StealthObserverPrincipals, vm/StealthStackObserver.h). A realm that has none
// (every realm but a sandbox of that world) is as Mozilla made it.
//
// The slot is a member of the realm (js/src/vm/Realm.h). It holds a reference,
// as `principals_` does: StealthSetRealmStackPrincipals (vm/StealthStackFrames.h)
// takes it, with the context of the realm's runtime, and the destructor of the
// slot gives it back with that context. The realm runs its members'
// destructors once, on the thread that deletes it: the sweeping thread of
// Realm::destroy (GC.cpp), which gives `principals_` back with the same
// context, or GCRuntime::finish for a realm that is still there when the
// runtime goes, before the context is deleted. A realm that never had a stack
// principal has nothing to give back.
struct StealthStackPrincipal {
  JSPrincipals* mPrincipals = nullptr;
  JSContext* mContext = nullptr;

  StealthStackPrincipal() = default;
  StealthStackPrincipal(const StealthStackPrincipal&) = delete;
  StealthStackPrincipal& operator=(const StealthStackPrincipal&) = delete;

  ~StealthStackPrincipal() {
    if (mPrincipals) {
      JS_DropPrincipals(mContext, mPrincipals);
    }
  }
};

// The readers of the stack principal that Mozilla's stack code calls
// (js/src/vm/ErrorObject.cpp, FrameIter.cpp, SavedStacks.cpp) are in this
// header, since Realm.h includes it and ErrorObject.cpp includes Realm.h, so
// that no file of Mozilla includes another header of ours for them. They are
// templates on the realm and the context: the realm is not complete here (the
// class follows the include in Realm.h), and a template body is checked where
// it is used, in the file that calls it, once the realm is complete.

// What the stack code asks of a realm: `<realm>->principals()` at the sites
// below. The answer of the sites is Mozilla's call on this view of the realm in
// place of the realm, so that the hook wraps the realm, `cx->realm()` or
// `iter.realm()`, and Mozilla's `->principals()` stays on its line.
class StealthStackRealm {
 public:
  explicit StealthStackRealm(JSPrincipals* aPrincipals)
      : mPrincipals(aPrincipals) {}
  const StealthStackRealm* operator->() const { return this; }
  JSPrincipals* principals() const { return mPrincipals; }

 private:
  JSPrincipals* mPrincipals;
};

// The principal a frame of |aRealm| is tagged with when a stack is captured
// (SavedStacks::insertFrames): the realm's stack principal, if it has one,
// else the realm's own.
template <typename RealmT>
inline StealthStackRealm StealthTagPrincipals(RealmT* aRealm) {
  JSPrincipals* stack = aRealm->mStealthStack.mPrincipals;
  return StealthStackRealm(stack ? stack : aRealm->principals());
}

// Mozilla's own test of whether a reader may see a frame tagged with |aFrame|
// (SavedFrameSubsumedByPrincipals, SavedStacks.cpp), which is file-static there.
// STEALTH-MIRROR(stack-frame-subsumes) SavedFrameSubsumedByPrincipals, the subsumes callback and its absence
template <typename CxT>
inline bool StealthSubsumes(CxT* aCx, JSPrincipals* aReader,
                            JSPrincipals* aFrame) {
  auto subsumes = aCx->runtime()->securityCallbacks->subsumes;
  return !subsumes || subsumes(aReader, aFrame);
}

// The principal a stack string or a frame is read with, for |aRealm| (the
// realm of the error, ErrorObject::getStack_impl). A realm that has a stack
// principal reads with it, so that it sees
// its own frames and the page's; a realm that has none reads with its own,
// which the frames tagged with a stack principal are not subsumed by. When
// |aRealm| is not the realm of the reader (the error is the realm's, the
// reader is |aCx|'s realm), the stack principal is used only if the principal
// the reader reads with subsumes it, so that a page that gets hold of an error
// of the sandbox does not read the sandbox's frames.
//
// Only a value filtered when it is read is read this way. A value stored on an
// object when it is made, the same for every reader (an Error's fileName,
// lineNumber and columnNumber, the string Error.captureStackTrace writes), is
// a snapshot of what the page sees: its site keeps Mozilla's call on the
// realm's own principal, the page's, and the frames tagged with the stack
// principal are not in it.
template <typename CxT, typename RealmT>
inline StealthStackRealm StealthObserverPrincipals(CxT* aCx, RealmT* aRealm) {
  JSPrincipals* stack = aRealm->mStealthStack.mPrincipals;
  if (!stack) {
    return StealthStackRealm(aRealm->principals());
  }
  RealmT* reader = aCx->realm();
  if (reader != aRealm &&
      !(reader && StealthSubsumes(
                      aCx, StealthTagPrincipals(reader)->principals(), stack))) {
    return StealthStackRealm(aRealm->principals());
  }
  return StealthStackRealm(stack);
}

#endif  // vm_StealthStackPrincipal_h
