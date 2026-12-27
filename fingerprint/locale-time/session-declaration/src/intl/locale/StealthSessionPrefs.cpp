/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/intl/StealthSessionPrefs.h"

#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPrefs_juggler.h"
#include "mozilla/StaticPrefs_stealthfox.h"
#include "mozilla/ThreadLocal.h"
#include "mozilla/intl/OSPreferences.h"
#include "nsAtom.h"
#include "nsCharSeparatedTokenizer.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla::intl {

void OrSessionLanguage(nsACString& aLanguage) {
  if (aLanguage.IsEmpty()) {
    auto declared = StaticPrefs::juggler_locale_override();
    aLanguage = *declared;
  }
}

void OrSessionTimezone(nsAString& aZone) {
  if (aZone.IsEmpty()) {
    auto declared = StaticPrefs::juggler_timezone_override();
    CopyUTF8toUTF16(*declared, aZone);
  }
}

// One entry of the containers' zones, "<userContextId>=<IANA zone>", or of
// their languages, "<userContextId>=<Accept-Language list>".
struct ContainerZone {
  uint32_t mUserContextId;
  nsCString mZone;
};

// The decimal id of an entry's key: digits only, and a value that fits.
static bool ParseUserContextId(const nsACString& aKey, uint32_t* aId) {
  if (aKey.IsEmpty()) {
    return false;
  }
  uint64_t value = 0;
  for (nsACString::size_type i = 0; i < aKey.Length(); ++i) {
    const char c = aKey.CharAt(i);
    if (c < '0' || c > '9') {
      return false;
    }
    value = value * 10 + uint64_t(c - '0');
    if (value > UINT32_MAX) {
      return false;
    }
  }
  *aId = uint32_t(value);
  return true;
}

// The well-formed entries of the map, in order, the first entry of an id only.
// The zones' entries are separated by ';', the languages' by '|': a list of
// languages holds ',' and ';' (q-values) itself.
static void ParseContainerEntries(const nsACString& aMap, char aSeparator,
                                  nsTArray<ContainerZone>& aEntries) {
  nsCCharSeparatedTokenizer entries(aMap, aSeparator);
  while (entries.hasMoreTokens()) {
    const nsDependentCSubstring entry(entries.nextToken());
    const int32_t equals = entry.FindChar('=');
    if (equals <= 0 || size_t(equals) + 1 >= entry.Length()) {
      continue;
    }
    uint32_t id;
    if (!ParseUserContextId(Substring(entry, 0, equals), &id)) {
      continue;
    }
    bool seen = false;
    for (const ContainerZone& known : aEntries) {
      seen |= known.mUserContextId == id;
    }
    if (!seen) {
      aEntries.AppendElement(
          ContainerZone{id, nsCString(Substring(entry, equals + 1))});
    }
  }
}

static void ParseContainerZones(const nsACString& aMap,
                                nsTArray<ContainerZone>& aEntries) {
  ParseContainerEntries(aMap, ';', aEntries);
}

bool ContainerTimezone(const nsACString& aMap, uint32_t aUserContextId,
                       nsAString& aZone) {
  nsTArray<ContainerZone> entries;
  ParseContainerZones(aMap, entries);
  for (const ContainerZone& entry : entries) {
    if (entry.mUserContextId == aUserContextId) {
      CopyUTF8toUTF16(entry.mZone, aZone);
      return true;
    }
  }
  return false;
}

// The ids whose entry differs between two maps whose entries are separated by
// aSeparator.
static void ContainerEntryChanges(const nsACString& aBefore,
                                  const nsACString& aAfter, char aSeparator,
                                  nsTArray<uint32_t>& aChanged) {
  aChanged.Clear();
  nsTArray<ContainerZone> before;
  nsTArray<ContainerZone> after;
  ParseContainerEntries(aBefore, aSeparator, before);
  ParseContainerEntries(aAfter, aSeparator, after);
  for (const ContainerZone& entry : before) {
    const ContainerZone* now = nullptr;
    for (const ContainerZone& candidate : after) {
      if (candidate.mUserContextId == entry.mUserContextId) {
        now = &candidate;
      }
    }
    if (!now || !now->mZone.Equals(entry.mZone)) {
      aChanged.AppendElement(entry.mUserContextId);
    }
  }
  for (const ContainerZone& entry : after) {
    if (!aChanged.Contains(entry.mUserContextId)) {
      bool inBefore = false;
      for (const ContainerZone& candidate : before) {
        inBefore |= candidate.mUserContextId == entry.mUserContextId;
      }
      if (!inBefore) {
        aChanged.AppendElement(entry.mUserContextId);
      }
    }
  }
}

void ContainerTimezoneChanges(const nsACString& aBefore,
                              const nsACString& aAfter,
                              nsTArray<uint32_t>& aChanged) {
  ContainerEntryChanges(aBefore, aAfter, ';', aChanged);
}

void ContainerLanguageChanges(const nsACString& aBefore,
                              const nsACString& aAfter,
                              nsTArray<uint32_t>& aChanged) {
  ContainerEntryChanges(aBefore, aAfter, '|', aChanged);
}

void OrContainerTimezone(uint32_t aUserContextId, nsAString& aZone) {
  if (aZone.IsEmpty()) {
    auto declared = StaticPrefs::stealthfox_timezone_containers();
    ContainerTimezone(*declared, aUserContextId, aZone);
  }
  OrSessionTimezone(aZone);
}

bool ContainerLanguage(const nsACString& aMap, uint32_t aUserContextId,
                       nsACString& aLanguage) {
  nsTArray<ContainerZone> entries;
  ParseContainerEntries(aMap, '|', entries);
  for (const ContainerZone& entry : entries) {
    if (entry.mUserContextId == aUserContextId) {
      aLanguage = entry.mZone;
      return true;
    }
  }
  return false;
}

void OrContainerLanguage(uint32_t aUserContextId, nsACString& aLanguage) {
  if (aLanguage.IsEmpty()) {
    auto declared = StaticPrefs::stealthfox_language_containers();
    ContainerLanguage(*declared, aUserContextId, aLanguage);
  }
  OrSessionLanguage(aLanguage);
}

void SessionLanguageTag(nsACString& aTag) {
  nsAutoCString list;
  OrSessionLanguage(list);
  PrimaryLanguageTag(list, aTag);
}

// The regional settings of the declared machine are its language. Only the
// input changes: LocaleService keeps the app locale unless the regional
// language matches it, and the fonts of text with no `lang` follow this list.
bool StealthDeclaredRegionalPrefsLocales(nsTArray<nsCString>& aRetVal) {
  nsAutoCString declared;
  SessionLanguageTag(declared);
  if (declared.IsEmpty()) {
    return false;
  }
  aRetVal.Clear();
  aRetVal.AppendElement(declared);
  return true;
}

bool SystemLocalesFromDeclared(const nsACString& aDeclared,
                               nsTArray<nsCString>& aLocales) {
  aLocales.Clear();
  nsTArray<nsCString> tags;
  nsCCharSeparatedTokenizer tokens(aDeclared, ',');
  while (tokens.hasMoreTokens()) {
    nsAutoCString tag(tokens.nextToken());
    int32_t q = tag.FindChar(';');
    if (q >= 0) {
      tag.Truncate(q);
    }
    tag.Trim(" \t");
    if (!tag.IsEmpty()) {
      tags.AppendElement(tag);
    }
  }
  for (const auto& tag : tags) {
    bool stoodForByARegionalTag = false;
    if (tag.FindChar('-') < 0) {
      for (const auto& other : tags) {
        stoodForByARegionalTag |= other.Length() > tag.Length() &&
                                  other.CharAt(tag.Length()) == '-' &&
                                  StringBeginsWith(other, tag);
      }
    }
    if (!stoodForByARegionalTag && !aLocales.Contains(tag)) {
      aLocales.AppendElement(tag);
    }
  }
  return !aLocales.IsEmpty();
}

bool SessionSystemLocales(nsTArray<nsCString>& aLocales) {
  nsAutoCString declared;
  OrSessionLanguage(declared);
  return SystemLocalesFromDeclared(declared, aLocales);
}

bool SessionSystemLocale(nsACString& aLocale) {
  nsTArray<nsCString> locales;
  if (!SessionSystemLocales(locales)) {
    return false;
  }
  aLocale = locales[0];
  return true;
}

static MOZ_THREAD_LOCAL(nsAtom*) sWorkerLanguage;

static bool EnsureWorkerLanguageSlot() {
  static const bool sInitialized = sWorkerLanguage.init();
  return sInitialized;
}

void SetWorkerLocaleLanguage(const nsACString& aDeclared) {
  if (!EnsureWorkerLanguageSlot()) {
    return;
  }
  nsAutoCString tag;
  PrimaryLanguageTag(aDeclared, tag);
  if (tag.IsEmpty()) {
    sWorkerLanguage.set(nullptr);  // nothing declared: the thread has no language of its own
    return;
  }
  ToLowerCase(tag);  // use lowercase for all language atoms
  // Kept for the life of the process: the slot holds a bare pointer, and the
  // thread that wrote it may outlive any one reference. A handful of tags at
  // most (one per language a session declares). Reachable, never freed.
  static StaticMutex sMutex MOZ_UNANNOTATED;
  static nsTArray<RefPtr<nsAtom>>* sKept = new nsTArray<RefPtr<nsAtom>>();
  RefPtr<nsAtom> atom = NS_Atomize(tag);
  {
    StaticMutexAutoLock lock(sMutex);
    if (!sKept->Contains(atom)) {
      sKept->AppendElement(atom);
    }
  }
  sWorkerLanguage.set(atom);
}

nsAtom* WorkerLocaleLanguage() {
  return EnsureWorkerLanguageSlot() ? sWorkerLanguage.get() : nullptr;
}

// The tags of an Accept-Language list as the page reads them, compared: lower
// case, "-" for "_", no q-value, no space, no empty entry.
static void NormalizedLanguageTags(const nsACString& aList,
                                   nsTArray<nsCString>& aTags) {
  nsCCharSeparatedTokenizer tokens(aList, ',');
  while (tokens.hasMoreTokens()) {
    nsAutoCString tag(tokens.nextToken());
    int32_t q = tag.FindChar(';');
    if (q >= 0) {
      tag.Truncate(q);
    }
    tag.Trim(" \t");
    tag.ReplaceChar('_', '-');
    ToLowerCase(tag);
    if (!tag.IsEmpty()) {
      aTags.AppendElement(tag);
    }
  }
}

bool StealthLanguageChangeAnnounced(const nsACString& aOld,
                                    const nsACString& aNew) {
  nsTArray<nsCString> before;
  NormalizedLanguageTags(aOld, before);
  if (before.IsEmpty()) {
    return false;
  }
  nsTArray<nsCString> after;
  NormalizedLanguageTags(aNew, after);
  return before != after;
}

void PrimaryLanguageTag(const nsACString& aList, nsACString& aTag) {
  aTag = aList;
  int32_t comma = aTag.FindChar(',');
  if (comma >= 0) {
    aTag.Truncate(comma);
  }
  aTag.Trim(" \t");
}

nsCString StealthPrimaryLanguageTag(const nsACString& aList) {
  nsCString tag;
  PrimaryLanguageTag(aList, tag);
  return tag;
}

}  // namespace mozilla::intl
