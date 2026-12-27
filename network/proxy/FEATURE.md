# network/proxy

Category: other
Prefs: network.proxy.type (Mozilla's own pref; its default is 0 here)
Test: netwerk/test/unit/test_stealth_system_proxy_is_off.js (xpcshell)

## What it does

The engine does not read the host's proxy settings. Mozilla's default of `network.proxy.type` is 5 (system): the proxy service then
creates the system settings object (on Windows, the WinINet Internet Settings key and its change watcher) and asks it for every
channel, even when Juggler gives the proxy. The default here is 0 (direct): the object is never created, and a lookup answers no
proxy before any host read. Juggler's channel filter is not touched. A profile or `extra_prefs` can still set another type.

## Hooks in Mozilla files

- `modules/libpref/init/StaticPrefList.yaml`, the value line of `network.proxy.type` (`value: 0  # STEALTH-HOOK(network/proxy)`):
  the default is born there. Its hunk is in this folder.

## Red without the hook

`test_stealth_system_proxy_is_off.js` puts a counting object in place of the system proxy settings and resolves a channel. With
Mozilla's default the service creates that object.

## Shape

chosen: hooks=1 files=1 removed=1 conflicts=0; a second declaration of the pref in StealthPrefs.js: hooks=0 files=0 removed=0 conflicts=0; why the file of Mozilla would keep the value 5 and a second file would override it without saying so.

The other shape touches no Mozilla file: StealthPrefs.js, included by modules/libpref/greprefs.js, would set network.proxy.type to 0 over the static default of StaticPrefList.yaml.
The pref would then have two declarations with two values, and a change Mozilla makes to its entry in StaticPrefList.yaml would not reach our line; test_stealth_prefs_declared_once.py refuses that form.
