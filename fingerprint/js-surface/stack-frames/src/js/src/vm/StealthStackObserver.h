/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_StealthStackObserver_h
#define vm_StealthStackObserver_h

#include "jsfriendapi.h"             // JS_IsDeadWrapper
#include "js/Principals.h"           // JSPrincipals, JSSecurityCallbacks
#include "vm/JSContext.h"            // JSContext::realm, runtime
#include "vm/JSObject.h"             // JSObject::nonCCWRealm
#include "vm/Realm.h"                // JS::Realm
#include "vm/StealthStackPrincipal.h"  // StealthStackPrincipal

// Feature fingerprint/js-surface/stack-frames: where the stack code reads the
// stack principal of a realm (vm/StealthStackPrincipal.h says what it is). A
// realm that has none gets what Mozilla's code had at every site.

// `.caller`: |aCaller| is the function the getter found as the caller, after
// CheckedUnwrapStatic (null when the reader has no access, or a dead wrapper).
// Gives back null when its realm has a stack principal that the reader does
// not subsume, which is what the getter's own censoring does with an object
// the reader has no access to (a content script's function, read by the
// page). Otherwise |aCaller| as it is.
inline JSObject* StealthCallerSeenBy(JSContext* aCx, JSObject* aCaller) {
  if (!aCaller || JS_IsDeadWrapper(aCaller)) {
    return aCaller;
  }
  JSPrincipals* stack = aCaller->nonCCWRealm()->mStealthStack.mPrincipals;
  if (!stack) {
    return aCaller;
  }
  JS::Realm* reader = aCx->realm();
  if (reader &&
      StealthSubsumes(aCx, StealthTagPrincipals(reader)->principals(), stack)) {
    return aCaller;
  }
  return nullptr;
}

#endif  // vm_StealthStackObserver_h
