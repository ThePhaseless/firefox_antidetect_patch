/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include "mozilla/RefPtr.h"
#include "nsIJugglerExitReflex.h"

namespace mozilla {

// The service Juggler asks about the road it decides (nsIJugglerExitReflex.idl). Everything it does is in netwerk/.
class nsJugglerExitReflex final : public nsIJugglerExitReflex {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIJUGGLEREXITREFLEX

  static already_AddRefed<nsIJugglerExitReflex> GetSingleton();

 private:
  nsJugglerExitReflex() = default;
  ~nsJugglerExitReflex() = default;
};

}  // namespace mozilla
