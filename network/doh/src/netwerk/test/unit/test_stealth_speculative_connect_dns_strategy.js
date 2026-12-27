/* Any copyright is dedicated to the Public Domain.
   http://creativecommons.org/publicdomain/zero/1.0/ */

"use strict";

// The DNS strategy of a speculative connection is the origin's where the lookup
// of the origin goes to the session's DoH, whatever the proxy of the connection
// leaves to itself.
//
// The course is Mozilla's: nsISpeculativeConnect.speculativeConnectWithOriginAttributes
// for a context, the proxy filter that answers for that context with a SOCKS5
// proxy that resolves the name itself (TRANSPARENT_PROXY_RESOLVES_HOST, the
// "remote DNS" proxy), and nsHttpConnectionMgr::DoSpeculativeConnectionInternal.
//
// Behind such a proxy the speculative connection does not connect: Mozilla skips
// it (nsSocketTransport::InitiateSocket, "skipping speculative connection ...
// with Local IP address [0.0.0.0]"). So the proxy is never asked to connect and
// the one reading is the DNS service's own: the dns-resolution-request
// notification of network.dns.notifyResolution, which it makes for every name it
// is asked for, whatever the type.
//
// With Mozilla's strategy for such a proxy (PROXY, GetProxyDNSStrategyHelper) no
// request starts: the name goes to the proxy. Where the lookup of the origin goes
// to the session's DoH (the context has an entry in network.trr.stealth.roads) the
// strategy is ORIGIN, and the same code asks the DNS for the HTTPS record of the
// origin before it connects (nsHttpHandler.cpp:2597 fetchHTTPSRR =
// EchConfigEnabled(); nsHttpConnectionMgr.cpp:3801-3810).
//
// The proxy has to exist so that the context has a proxy; it records what it is
// asked and refuses it, and no server of the DoH answers here.

const CONTEXT_ON_THE_LIST = 6;
const CONTEXT_OUTSIDE_THE_LIST = 7;
const DOH_HOST = "doh.example.com";
// The time a healthy run is allowed for the notification to arrive, never a
// measure: past it the assertion fails and says which notification it waited for.
const WAIT_MS = 20000;

const gProxyService = Cc[
  "@mozilla.org/network/protocol-proxy-service;1"
].getService(Ci.nsIProtocolProxyService);

let gSocks;
let gProxyInfo;
let gDnsRequests = [];

// A SOCKS5 server that records the name and the port of every CONNECT and
// refuses it (reply 05, connection refused). It never connects anywhere.
class SocksRecorder {
  constructor() {
    this.requests = [];
    this._transports = [];
    this._server = Cc["@mozilla.org/network/server-socket;1"].createInstance(
      Ci.nsIServerSocket
    );
    this._server.init(-1, true, -1);
    this._server.asyncListen(this);
  }

  get port() {
    return this._server.port;
  }

  onSocketAccepted(aServer, aTransport) {
    this._transports.push(aTransport);
    const input = aTransport.openInputStream(0, 0, 0);
    const output = aTransport.openOutputStream(
      Ci.nsITransport.OPEN_BLOCKING,
      0,
      0
    );
    const binary = Cc["@mozilla.org/binaryinputstream;1"].createInstance(
      Ci.nsIBinaryInputStream
    );
    binary.setInputStream(input);
    const state = { stage: 0, buffer: "" };
    const reader = {
      onInputStreamReady: stream => {
        try {
          const available = stream.available();
          if (available) {
            state.buffer += binary.readBytes(available);
          }
        } catch (e) {
          return; // closed
        }
        this._step(state, output);
        if (state.stage < 2) {
          stream.asyncWait(reader, 0, 0, Services.tm.mainThread);
        }
      },
    };
    input.asyncWait(reader, 0, 0, Services.tm.mainThread);
  }

  onStopListening() {}

  _step(aState, aOutput) {
    const b = aState.buffer;
    if (aState.stage == 0) {
      // The greeting: version, the number of methods, the methods.
      if (b.length < 2 || b.length < 2 + b.charCodeAt(1)) {
        return;
      }
      aState.buffer = b.slice(2 + b.charCodeAt(1));
      aOutput.write("\x05\x00", 2); // no authentication
      aState.stage = 1;
    }
    if (aState.stage == 1) {
      // The request: version, command, 0, the type of the address, the address, the port.
      const r = aState.buffer;
      if (r.length < 5) {
        return;
      }
      const type = r.charCodeAt(3);
      let host;
      let end;
      if (type == 3) {
        end = 5 + r.charCodeAt(4) + 2;
        host = r.slice(5, end - 2);
      } else if (type == 1) {
        end = 4 + 4 + 2;
        host = [4, 5, 6, 7].map(i => r.charCodeAt(i)).join(".");
      } else {
        end = 4 + 16 + 2;
        host = "ipv6-literal";
      }
      if (r.length < end) {
        return;
      }
      const port = (r.charCodeAt(end - 2) << 8) | r.charCodeAt(end - 1);
      this.requests.push({ host, port });
      aOutput.write("\x05\x05\x00\x01\x00\x00\x00\x00\x00\x00", 10);
      aState.stage = 2;
    }
  }

  indexOfRequest(aHost) {
    return this.requests.findIndex(r => r.host == aHost);
  }

  close() {
    for (const transport of this._transports) {
      try {
        transport.close(Cr.NS_OK);
      } catch (e) {}
    }
    this._server.close();
  }
}

// The proxy of the contexts that have one: the SOCKS5 server above, which
// resolves names itself. Any other context is left as Mozilla answers.
const gFilter = {
  QueryInterface: ChromeUtils.generateQI(["nsIProtocolProxyChannelFilter"]),
  applyFilter(aChannel, aDefaultProxyInfo, aCallback) {
    const context = aChannel.loadInfo.originAttributes.userContextId;
    const proxied =
      context == CONTEXT_ON_THE_LIST || context == CONTEXT_OUTSIDE_THE_LIST;
    aCallback.onProxyFilterResult(proxied ? gProxyInfo : aDefaultProxyInfo);
  },
};

const gDnsObserver = {
  observe(aSubject, aTopic, aData) {
    gDnsRequests.push(aData);
  },
};

// The callbacks of a speculative connection that has none to give: a filter
// is registered, and Mozilla's code refuses a speculative connection with no
// callbacks then.
const gCallbacks = {
  QueryInterface: ChromeUtils.generateQI(["nsIInterfaceRequestor"]),
  getInterface() {
    throw Components.Exception("", Cr.NS_ERROR_NO_INTERFACE);
  },
};

function waitUntil(aCondition, aMilliseconds) {
  return new Promise(resolve => {
    const start = Date.now();
    (function poll() {
      if (aCondition()) {
        resolve(true);
      } else if (Date.now() - start > aMilliseconds) {
        resolve(false);
      } else {
        do_timeout(25, poll);
      }
    })();
  });
}

// A speculative connection to https://<host>/ made for the context.
function speculate(aHost, aUserContextId) {
  Services.io
    .QueryInterface(Ci.nsISpeculativeConnect)
    .speculativeConnectWithOriginAttributes(
      Services.io.newURI("https://" + aHost + "/"),
      { userContextId: aUserContextId },
      gCallbacks,
      false
    );
}

function printRequestsOfTheProxy(aHost) {
  info(
    "requests of the proxy, in order: " +
      gSocks.requests.map(r => r.host + ":" + r.port).join(", ") +
      "; the origin " +
      aHost +
      " is the " +
      (gSocks.indexOfRequest(aHost) + 1) +
      "th, the DoH " +
      DOH_HOST +
      " the " +
      (gSocks.indexOfRequest(DOH_HOST) + 1) +
      "th (0: none)"
  );
}

add_setup(async function () {
  do_get_profile();

  gSocks = new SocksRecorder();
  gProxyInfo = gProxyService.newProxyInfo(
    "socks",
    "127.0.0.1",
    gSocks.port,
    "",
    "",
    Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST,
    -1,
    null
  );

  // The HTTPS record is asked for by a speculative connection when ECH is on
  // (the default), and the DNS service tells every name it is asked for.
  Services.prefs.setBoolPref("network.dns.echconfig.enabled", true);
  Services.prefs.setBoolPref("network.dns.notifyResolution", true);
  // The DoH of the session: its server, and the roads of the contexts that have a proxy.
  Services.prefs.setCharPref(
    "network.trr.uri",
    "https://" + DOH_HOST + "/dns-query"
  );
  Services.prefs.setCharPref(
    "network.trr.stealth.roads",
    String(CONTEXT_ON_THE_LIST) + "=socks5,name,address,v4,v6:2001:db8::1"
  );

  Services.obs.addObserver(gDnsObserver, "dns-resolution-request");
  gProxyService.registerChannelFilter(gFilter, 0);

  registerCleanupFunction(() => {
    gProxyService.unregisterChannelFilter(gFilter);
    Services.obs.removeObserver(gDnsObserver, "dns-resolution-request");
    Services.prefs.clearUserPref("network.trr.stealth.roads");
    Services.prefs.clearUserPref("network.trr.uri");
    Services.prefs.clearUserPref("network.dns.notifyResolution");
    Services.prefs.clearUserPref("network.dns.echconfig.enabled");
    gSocks.close();
  });
});

// One task, one course for both contexts: the context outside the list first
// (the control), the one on the list second, the two calls with nothing awaited
// between them, so both go the same way in the same order: the proxy service on
// the main thread, then the socket thread. A request of the DNS for the origin of
// the first would be made before the one for the second.
add_task(async function test_a_context_on_the_list_asks_the_dns_for_its_origin_and_one_outside_it_does_not() {
  const outside = "outside.speculative.example.com";
  const inside = "inside.speculative.example.com";
  speculate(outside, CONTEXT_OUTSIDE_THE_LIST);
  speculate(inside, CONTEXT_ON_THE_LIST);

  info(
    "waiting for the dns-resolution-request notification of " +
      inside +
      " (the origin of context " +
      CONTEXT_ON_THE_LIST +
      ", on the list), up to " +
      WAIT_MS +
      " ms; " +
      outside +
      " (context " +
      CONTEXT_OUTSIDE_THE_LIST +
      ", outside it) must not be asked for"
  );
  Assert.ok(
    await waitUntil(() => gDnsRequests.includes(inside), WAIT_MS),
    "the DNS service is asked for the origin of a context on the list"
  );
  // The control, read at this instant: a request for the origin of the context
  // outside the list would have been made before the one for the context on the list.
  Assert.ok(
    !gDnsRequests.includes(outside),
    "the DNS service is not asked for the origin of a context outside the list"
  );

  // Readings, not assertions, and nothing is waited for.
  info("names the DNS service was asked for, in order: " + gDnsRequests.join(", "));
  printRequestsOfTheProxy(inside);
});
