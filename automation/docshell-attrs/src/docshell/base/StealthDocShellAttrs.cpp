/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The attribute Juggler sets; see nsIDocShell.idl for where it is read
// (fileInputInterceptionEnabled by HTMLInputElement, the file picker). It is
// declared by NS_DECL_NSIDOCSHELL and backed by a bit-field of nsDocShell that
// is false from construction (a default member initialiser in the header): a
// docshell the automation never wrote to does not intercept a file picker. The
// IDL declares it after synchronizeLayoutHistoryState.

#include "nsDocShell.h"

NS_IMETHODIMP
nsDocShell::GetFileInputInterceptionEnabled(bool* aEnabled) {
  *aEnabled = mFileInputInterceptionEnabled;
  return NS_OK;
}

NS_IMETHODIMP
nsDocShell::SetFileInputInterceptionEnabled(bool aEnabled) {
  mFileInputInterceptionEnabled = aEnabled;
  return NS_OK;
}
