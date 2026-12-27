/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_STEALTHMEDIAENUMERATION_H_
#define DOM_MEDIA_STEALTHMEDIAENUMERATION_H_

#include <cstdint>
#include <type_traits>
#include <utility>

#include "mozilla/Logging.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "nsThreadUtils.h"

namespace mozilla {

// What the declared enumeration did, from inside the engine, for a test that
// must not depend on the load of the machine it runs on: the declared wait it
// dispatched, and whether the host's devices and speakers were asked.
// MOZ_LOG=StealthMediaEnumeration:4.
inline LazyLogModule gStealthMediaEnumerationLog("StealthMediaEnumeration");

// With the enumeration declared (zoom.stealth.media.enumeration_ms != 0) the
// WebRTC backend asks the host for nothing: cameras and microphones of a
// declared session are fake ones and there are no fake speakers, so the
// backend's device listeners and its speaker list would be the only parts of an
// enumeration that reach the machine, at the machine's own speed.
// Each guard logs its own answer, so that the test sees that the guard is there
// and not only that the host was not asked elsewhere.
inline bool StealthHostMayBeAsked(const char* aWhat) {
  const bool asked = StaticPrefs::zoom_stealth_media_enumeration_ms() == 0;
  MOZ_LOG(gStealthMediaEnumerationLog, LogLevel::Info,
          ("host %s asked: %s", aWhat, asked ? "yes" : "no"));
  return asked;
}

inline bool StealthHostDevicesMayBeAsked() {
  return StealthHostMayBeAsked("devices");
}

inline bool StealthHostSpeakersMayBeAsked() {
  return StealthHostMayBeAsked("speakers");
}

// The resolve callback of MediaManager::GetPhysicalDevices,
// as a declared enumeration runs it. It is the callback Mozilla passes to
// Then, unchanged, held inside this one, which has the same operator() (the
// parameter type is spelled out because MozPromise::Then takes the address of
// the callback's operator(), so it cannot be a generic lambda). It runs on the
// same event-loop hop as Mozilla's callback would, and reads the pref there.
//
// A declared enumeration takes the declared time, on every host, instead of the
// host's speakers' time. The list is then kept as Firefox keeps it, so only
// the first one of the session waits, as on a real machine. With the pref at 0
// the callback runs now, on the same stack, with the same value. Otherwise the
// callback and the value are moved into a runnable that runs after the declared
// time. Called on the main thread.
template <typename Resolve, typename Method>
class StealthDeferredResolve;

template <typename Resolve, typename Class, typename Value>
class StealthDeferredResolve<Resolve, void (Class::*)(Value)> {
 public:
  explicit StealthDeferredResolve(Resolve aResolve)
      : mResolve(std::move(aResolve)) {}

  void operator()(Value aValue) {
    if (uint32_t ms = StaticPrefs::zoom_stealth_media_enumeration_ms()) {
      MOZ_LOG(gStealthMediaEnumerationLog, LogLevel::Info,
              ("declared wait: %u ms", ms));
      NS_DelayedDispatchToCurrentThread(
          NS_NewRunnableFunction(
              "MediaManager::DeclaredEnumeration",
              [resolve = std::move(mResolve),
               value = std::move(aValue)]() mutable {
                resolve(std::move(value));
              }),
          ms);
      return;
    }
    mResolve(std::move(aValue));
  }

 private:
  Resolve mResolve;
};

// aResolve is Mozilla's resolve callback, a mutable lambda with one parameter
// and no result, passed as an rvalue; the result is the callback to hand to
// Then in its place.
template <typename Resolve>
auto StealthDeclaredEnumeration(Resolve&& aResolve) {
  using Callback = std::decay_t<Resolve>;
  return StealthDeferredResolve<Callback, decltype(&Callback::operator())>(
      std::forward<Resolve>(aResolve));
}

}  // namespace mozilla

#endif  // DOM_MEDIA_STEALTHMEDIAENUMERATION_H_
