/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include "mozilla/MozPromise.h"
#include "mozilla/RefPtr.h"
#include "nsCOMPtr.h"
#include "nsIJugglerBodyTee.h"
#include "nsISerialEventTarget.h"
#include "nsIStreamListener.h"
#include "nsString.h"

namespace mozilla {

class JugglerBodySink;
class JugglerListenerForwarder;

// What a promise of this component says: true when every byte of a body is on disk (or the folder is gone), false when it is not. Never
// rejected. Not exclusive: finish() and giveUp() answer a second call with the same promise.
typedef MozPromise<bool, nsresult, /* IsExclusive = */ false> JugglerBodyPromise;

// The copy of one body (nsIJugglerBodyCopy). Main thread only: what the queue touches is the sink, which is thread-safe.
// The promises are MozPromises of bool (see nsIJugglerBodyCopy for what the bool says), so that a gtest tests them without JavaScript;
// the DOM promise of the XPCOM methods is made from them.
class JugglerBodyCopy final : public nsIJugglerBodyCopy {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIJUGGLERBODYCOPY

  JugglerBodyCopy(nsIStreamListener* aTee, JugglerListenerForwarder* aForwarder, JugglerBodySink* aSink);

  // The tee, null once the copy was finished or given up.
  already_AddRefed<nsIStreamListener> Listener() const;
  // The same as finish() and giveUp(), as MozPromises resolved on the queue.
  RefPtr<JugglerBodyPromise> FinishCopy();
  RefPtr<JugglerBodyPromise> GiveUpCopy();

 private:
  ~JugglerBodyCopy();

  nsCOMPtr<nsIStreamListener> mTee;
  // What the tee hands the chunks to; it holds the original listener. Let go with the tee.
  RefPtr<JugglerListenerForwarder> mForwarder;
  RefPtr<JugglerBodySink> mSink;
  RefPtr<JugglerBodyPromise> mFinished;
  RefPtr<JugglerBodyPromise> mGone;
};

// The service Juggler asks for the copy of a body and for the cleanup of the folder of the bodies.
class nsJugglerBodyTee final : public nsIJugglerBodyTee {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIJUGGLERBODYTEE

  static already_AddRefed<nsIJugglerBodyTee> GetSingleton();

  // The one serial queue of the browser, made at the first use. Null after the shutdown of XPCOM.
  static already_AddRefed<nsISerialEventTarget> Queue();
  // The copy of a body written to aPath, going on to aOriginalListener.
  static nsresult OpenCopy(const nsAString& aPath, nsIStreamListener* aOriginalListener, JugglerBodyCopy** aCopy);
  // The folder and what is in it, removed on the queue after what was queued before. Resolved with whether it is gone.
  static RefPtr<JugglerBodyPromise> RemoveFolderOnQueue(const nsAString& aPath);

 private:
  nsJugglerBodyTee() = default;
  ~nsJugglerBodyTee() = default;
};

}  // namespace mozilla
