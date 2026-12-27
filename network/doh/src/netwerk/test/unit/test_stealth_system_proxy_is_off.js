/* Any copyright is dedicated to the Public Domain.
   http://creativecommons.org/publicdomain/zero/1.0/ */

"use strict";

// The engine does not read the host's proxy settings: the default of network.proxy.type is 0 (direct), not Mozilla's 5 (system).
// With 5 the proxy service creates the system settings object (on Windows: the WinINet Internet Settings key and its watcher) and asks
// it for every channel. Here the object is a mock that counts: at the default, the service neither creates it nor asks it.

const { NetUtil } = ChromeUtils.importESModule(
  "resource://gre/modules/NetUtil.sys.mjs"
);
const { MockRegistrar } = ChromeUtils.importESModule(
  "resource://testing-common/MockRegistrar.sys.mjs"
);

let created = 0;
let asked = 0;

const systemSettings = {
  QueryInterface: ChromeUtils.generateQI(["nsISystemProxySettings"]),
  get mainThreadOnly() {
    created++;
    return true;
  },
  PACURI: "",
  getProxyForURI() {
    asked++;
    return "DIRECT";
  },
};

add_task(async function test_the_default_reads_no_system_proxy_settings() {
  const contract = "@mozilla.org/system-proxy-settings;1";
  const cid = MockRegistrar.register(contract, () => {
    created++;
    return systemSettings;
  });
  registerCleanupFunction(() => {
    MockRegistrar.unregister(cid);
    Services.prefs.clearUserPref("network.proxy.type");
  });

  Assert.equal(
    Services.prefs.getDefaultBranch("").getIntPref("network.proxy.type"),
    0,
    "the default of the proxy type is direct"
  );

  const pps = Cc["@mozilla.org/network/protocol-proxy-service;1"].getService(
    Ci.nsIProtocolProxyService
  );
  // Make the service read the type again, then leave it on the default.
  Services.prefs.setIntPref("network.proxy.type", 1);
  Services.prefs.clearUserPref("network.proxy.type");

  const channel = NetUtil.newChannel({
    uri: "http://example.com/",
    loadUsingSystemPrincipal: true,
  });
  const info = await new Promise(resolve => {
    pps.asyncResolve(channel, 0, {
      QueryInterface: ChromeUtils.generateQI(["nsIProtocolProxyCallback"]),
      onProxyAvailable(request, ch, proxyInfo) {
        resolve(proxyInfo);
      },
    });
  });

  Assert.equal(pps.proxyConfigType, 0, "the service runs on the default");
  Assert.equal(info, null, "no proxy");
  Assert.equal(created, 0, "the system settings object is never created");
  Assert.equal(asked, 0, "the system settings are never asked");
});
