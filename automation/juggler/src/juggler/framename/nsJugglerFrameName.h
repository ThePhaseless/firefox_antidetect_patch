/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include "nsIJugglerFrameName.h"

namespace mozilla {

class nsJugglerFrameName final : public nsIJugglerFrameName {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIJUGGLERFRAMENAME

  nsJugglerFrameName() = default;

 private:
  ~nsJugglerFrameName() = default;
};

}  // namespace mozilla
