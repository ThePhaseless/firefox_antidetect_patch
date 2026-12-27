/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include "nsString.h"

namespace mozilla {

// When the name of one frame element is said. A page can change it as often as it likes and time the loop: the first change of a task is
// said at once, the others once at the end of that task, and a name that was the last one said is not said again.
class JugglerFrameNameTeller {
 public:
  // True for the first change of a task: the caller says the name now and calls OnTaskEnd when the task ends.
  bool OnChange() {
    if (mWaiting) {
      return false;
    }
    mWaiting = true;
    return true;
  }

  void OnTaskEnd() { mWaiting = false; }

  // True when aName is to be said, and it is then the last one said.
  bool Take(const nsAString& aName) {
    if (mSaid && mLast.Equals(aName)) {
      return false;
    }
    mSaid = true;
    mLast = aName;
    return true;
  }

  // Someone new listens: the next name is said whatever the last one was.
  void Forget() { mSaid = false; }

 private:
  bool mWaiting = false;
  bool mSaid = false;
  nsString mLast;
};

}  // namespace mozilla
