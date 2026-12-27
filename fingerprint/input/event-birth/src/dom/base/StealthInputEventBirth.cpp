/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthInputEventBirth.h"

#include "chrome/common/ipc_message.h"
#include "chrome/common/ipc_message_utils.h"
#include "ipc/IPCMessageUtilsSpecializations.h"
#include "mozilla/TextInputProcessor.h"
#include "nsContentUtils.h"

namespace mozilla {

// Stealthfox [F418]: see StealthInputEventBirth.h. A message that is written
// and read here, never sent.
uint64_t StealthTicksOf(TimeStamp aInstant) {
  IPC::Message message(MSG_ROUTING_NONE, 0);
  {
    IPC::MessageWriter writer(message);
    IPC::WriteParam(&writer, aInstant);
  }
  IPC::MessageReader reader(message);
  uint64_t ticks = 0;
  const bool read = IPC::ReadParam(&reader, &ticks);
  MOZ_RELEASE_ASSERT(read);
  return ticks;
}

TimeStamp StealthInstantOfTicks(uint64_t aTicks) {
  IPC::Message message(MSG_ROUTING_NONE, 0);
  {
    IPC::MessageWriter writer(message);
    IPC::WriteParam(&writer, aTicks);
  }
  IPC::MessageReader reader(message);
  TimeStamp instant;
  const bool read = IPC::ReadParam(&reader, &instant);
  MOZ_RELEASE_ASSERT(read);
  return instant;
}

/**
 * Stealthfox [B299]: nsITextInputProcessor.setNextKeyBirth(). Declared by
 * the idl line of the interface (NS_DECL_NSITEXTINPUTPROCESSOR), defined here
 * and not in TextInputProcessor.cpp: chrome only, as the rest of the
 * interface, then the birth and the page of the next key are stored in the
 * processor's field mStealthKeyBirth, for the scope that keydown(), keyup()
 * and commitCompositionWith() open to take.
 */
NS_IMETHODIMP TextInputProcessor::SetNextKeyBirth(double aBirthTicks,
                                                  uint64_t aPageId) {
  return StealthSetNextKeyBirth(mStealthKeyBirth, aBirthTicks, aPageId,
                                nsContentUtils::IsCallerChrome());
}

}  // namespace mozilla
