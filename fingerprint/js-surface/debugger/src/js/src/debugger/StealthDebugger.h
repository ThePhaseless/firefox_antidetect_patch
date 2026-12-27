/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Invisible attach of a Debugger (feature debugger-invisible-attach).
//
// A Debugger object whose property stealthMode is true (Juggler sets it right
// after `new Debugger()`, juggler/content/Runtime.js, before any addDebuggee)
// tracks its debuggee globals without being known to their realms: it is not in
// Realm::debuggers_ and the realm does not enter debug mode, so hasDebuggers()
// stays false, Ion stays on and a page sees a never-debugged realm.
// executeInGlobal and GC teardown use debuggees and debuggeeZones, not
// debuggers_, so Juggler keeps working.
//
// removeDebuggeeGlobal can run during a GC sweep, where no JS property can be
// read, so it does not ask the mode again: it erases from the realm's
// debuggers_ only the entry that is there (StealthDebuggerListed).

#ifndef debugger_StealthDebugger_h
#define debugger_StealthDebugger_h

#include "js/ErrorReport.h"         // for JS_ReportOutOfMemory
#include "js/PropertyAndElement.h"  // for JS_GetProperty
#include "js/RootingAPI.h"          // for JS::Rooted
#include "js/TypeDecls.h"           // for JSContext, JSObject
#include "js/Value.h"               // for JS::Value

namespace mozilla {

// Reads the stealthMode property of the Debugger object. Called in the
// debugger's realm, where the object lives, and outside any no-GC region
// (JS_GetProperty can run JS). A failed read counts as not stealth.
inline bool StealthDebuggerReadMode(JSContext* cx, JSObject* debuggerObject) {
  JS::Rooted<JSObject*> dbgObj(cx, debuggerObject);
  JS::Rooted<JS::Value> stealthVal(cx);
  return JS_GetProperty(cx, dbgObj, "stealthMode", &stealthVal) &&
         stealthVal.isTrue();
}

// Whether the realm's debugger vector has an entry for aDebugger. A debuggee
// added in stealth mode has none. Reads the vector only, so it can run during a
// GC sweep.
template <typename Entries, typename Dbg>
inline bool StealthDebuggerListed(const Entries& entries, const Dbg* aDebugger) {
  for (const auto& entry : entries) {
    if (entry.dbg.unbarrieredGet() == aDebugger) {
      return true;
    }
  }
  return false;
}

// STEALTH-MIRROR(debugger-track-debuggee) Debugger::addDebuggeeGlobal, steps (2) and (3)
// The whole attach of an invisible debuggee: the global in debuggees and its
// zone in debuggeeZones, both or neither.
template <typename Debuggees, typename Zones, typename Global>
inline bool StealthDebuggerTrack(JSContext* cx, Debuggees& debuggees,
                                 Zones& debuggeeZones, const Global& global) {
  if (!debuggees.put(global)) {
    JS_ReportOutOfMemory(cx);
    return false;
  }
  if (!debuggeeZones.put(global->zone())) {
    debuggees.remove(global);
    JS_ReportOutOfMemory(cx);
    return false;
  }
  return true;
}

}  // namespace mozilla

#endif  // debugger_StealthDebugger_h
