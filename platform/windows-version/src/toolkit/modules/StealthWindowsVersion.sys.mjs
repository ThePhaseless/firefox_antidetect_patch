/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The version of Windows that the registry values of the version answer.
//
// The version is born in the process environment block of every process, from
// the declaration the launcher gives in STEALTHFOX_WINDOWS_VERSION
// ("10.0.<build>.<ubr>", toolkit/xre/StealthWindowsVersion.h). The update build
// number (UBR) is not in that block, and Firefox reads it, with the build,
// from the registry key HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion
// (telemetry, the update URL, the targeting of experiments). WindowsRegistry
// asks this file first: for those three values of that key the answer is the
// declaration, so that the registry and the process say one version.
//
// The declaration is answered only when the process itself runs the declared
// build (Services.sysinfo, which reads it from the process environment block),
// that is, when the two places are one truth. The grammar is the one of the C++
// parser: exactly "10.0.<build>.<ubr>", decimal digits only, build 1..65535,
// ubr 0..4294967295.

const kKeyPath = "software\\microsoft\\windows nt\\currentversion";
const kStrings = new Set(["currentbuild", "currentbuildnumber"]);

function declaration() {
  let text = Services.env.get("STEALTHFOX_WINDOWS_VERSION");
  let match = /^10\.0\.(\d+)\.(\d+)$/.exec(text);
  if (!match) {
    return null;
  }
  let build = Number(match[1]);
  let ubr = Number(match[2]);
  if (!(build >= 1 && build <= 65535) || !(ubr >= 0 && ubr <= 4294967295)) {
    return null;
  }
  return { build, ubr };
}

export function stealthDeclaresWindowsVersionValue(aRoot, aPath, aKey) {
  if (
    aRoot !== Ci.nsIWindowsRegKey.ROOT_KEY_LOCAL_MACHINE ||
    typeof aPath != "string" ||
    typeof aKey != "string" ||
    aPath.toLowerCase() != kKeyPath
  ) {
    return false;
  }
  let name = aKey.toLowerCase();
  if (!kStrings.has(name) && name != "ubr") {
    return false;
  }
  let declared = declaration();
  if (!declared) {
    return false;
  }
  try {
    return Number(Services.sysinfo.getProperty("build")) === declared.build;
  } catch {
    return false;
  }
}

export function stealthWindowsVersionValue(aKey) {
  let declared = declaration();
  if (aKey.toLowerCase() == "ubr") {
    return declared.ubr;
  }
  return String(declared.build);
}
