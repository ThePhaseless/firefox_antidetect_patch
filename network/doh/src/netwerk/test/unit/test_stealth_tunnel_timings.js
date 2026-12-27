/* Any copyright is dedicated to the Public Domain.
   http://creativecommons.org/publicdomain/zero/1.0/ */

"use strict";

// The timings of a request that opens a tunnel through an HTTP or an HTTPS proxy are the ones a user with no proxy has: connectEnd is the
// end of the TLS handshake with the site (for a plain-text origin, the 200 of the proxy), secureConnectionStart is the start of that
// handshake (none for a plain-text origin), and requestStart is after connectEnd. A page reads them from the resource timing
// (connectEnd, secureConnectionStart, requestStart); here they are read from the channel the page's request is made on
// (nsITimedChannel), the one place the resource timing takes them from.
//
// The course is Mozilla's: a channel with a proxy filter that answers an HTTP or an HTTPS proxy that CONNECTs, the connection manager,
// a real TLS handshake with a real TLS server socket for the site and for the HTTPS proxy. The proxy is a socket in this process: it
// reads the CONNECT, holds the 200 for strictly longer than ANSWER_DELAY_MS (a stimulus of the proxy: the answer of a real proxy takes
// a round trip, and here it takes long enough that no clock tick can mix the time of the TCP connection with the time of the answer),
// and forwards the bytes.
//
// There is one clock and no tolerance. connectStart is taken before the CONNECT is written, so before the proxy reads it. The proxy
// takes ChromeUtils.now() (TimeStamp::Now(), the monotonic clock the network code stamps the channel with) when it has read the CONNECT
// and holds the 200 until that clock is strictly more than ANSWER_DELAY_MS later. A time the channel stamps when the 200 is written or
// later is therefore at least ANSWER_DELAY_MS after connectStart. The times of the channel are a creation time plus a difference of
// two TimeStamps, cut to the microsecond (the cast to PRTime), so the difference of two of them is a difference of TimeStamps cut to
// the microsecond: the wait is strictly longer than ANSWER_DELAY_MS, and the CONNECT travels before the proxy reads it, which more than
// covers the cut. On the old code, connectEnd (the TCP connection to the proxy) and requestStart (the CONNECT) are a few milliseconds
// from connectStart: red.

do_get_profile();
// Ensure PSM is initialized
Cc["@mozilla.org/psm;1"].getService(Ci.nsISupports);

const { NetUtil } = ChromeUtils.importESModule(
  "resource://gre/modules/NetUtil.sys.mjs"
);
const { setTimeout } = ChromeUtils.importESModule(
  "resource://gre/modules/Timer.sys.mjs"
);

const pps = Cc["@mozilla.org/network/protocol-proxy-service;1"].getService(
  Ci.nsIProtocolProxyService
);
const certOverrideService = Cc[
  "@mozilla.org/security/certoverride;1"
].getService(Ci.nsICertOverrideService);
const socketTransportService = Cc[
  "@mozilla.org/network/socket-transport-service;1"
].getService(Ci.nsISocketTransportService);

// How long the proxy holds the 200 after it has read the CONNECT: strictly longer than this, on the monotonic clock of the times of the
// channel (ChromeUtils.now()).
const ANSWER_DELAY_MS = 300;

// The certificate of the TLS servers: the one the tests of the network code that run a TLS server socket use (getTestServerCertificate
// of head_channels.js: the "Test End-entity" certificate of client-cert.p12, with its private key). It is imported once.
let gCert = null;
async function getCert() {
  if (!gCert) {
    gCert = await getTestServerCertificate();
    Assert.ok(!!gCert, "the certificate of the TLS servers");
  }
  return gCert;
}

// The text the stream gives, up to the empty line that ends a head.
function readHead(input) {
  return new Promise((resolve, reject) => {
    const reader = Cc["@mozilla.org/scriptableinputstream;1"].createInstance(
      Ci.nsIScriptableInputStream
    );
    reader.init(input);
    let text = "";
    const callback = {
      onInputStreamReady() {
        try {
          text += reader.read(reader.available());
        } catch (e) {
          reject(e);
          return;
        }
        if (text.includes("\r\n\r\n")) {
          resolve(text);
          return;
        }
        input.asyncWait(callback, 0, 0, Services.tm.currentThread);
      },
    };
    input.asyncWait(callback, 0, 0, Services.tm.currentThread);
  });
}

function writeAll(output, text) {
  let sent = 0;
  while (sent < text.length) {
    sent += output.write(text.slice(sent), text.length - sent);
  }
}

// One connection a server accepted: its two streams, and, for a TLS server, when its handshake is done.
class Accepted {
  constructor(transport, tls) {
    this.input = transport.openInputStream(0, 0, 0);
    this.output = transport.openOutputStream(0, 0, 0);
    this.handshake = tls
      ? new Promise(resolve => {
          transport.securityCallbacks
            .getInterface(Ci.nsITLSServerConnectionInfo)
            .setSecurityObserver({ onHandshakeDone: () => resolve() });
        })
      : Promise.resolve();
  }
}

// A server socket of this process: TLS (a certificate) or plain. onConnection gets every connection after its handshake.
class Server {
  constructor(tls, cert, onConnection) {
    this.tls = tls;
    this.cert = cert;
    this.onConnection = onConnection;
    if (tls) {
      this.socket = Cc["@mozilla.org/network/tls-server-socket;1"].createInstance(
        Ci.nsITLSServerSocket
      );
      this.socket.init(-1, true, -1);
      this.socket.serverCert = cert;
      this.socket.setSessionTickets(false);
      this.socket.setRequestClientCertificate(Ci.nsITLSServerSocket.REQUEST_NEVER);
    } else {
      this.socket = Cc["@mozilla.org/network/server-socket;1"].createInstance(
        Ci.nsIServerSocket
      );
      this.socket.init(-1, true, -1);
    }
    this.socket.asyncListen(this);
  }

  get port() {
    return this.socket.port;
  }

  onSocketAccepted(socket, transport) {
    const accepted = new Accepted(transport, this.tls);
    accepted.handshake.then(() => this.onConnection(accepted));
  }

  onStopListening() {}

  close() {
    this.socket.close();
  }
}

// The site: it answers every request with a few bytes.
function startSite(tls, cert) {
  return new Server(tls, cert, async accepted => {
    await readHead(accepted.input);
    writeAll(
      accepted.output,
      "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"
    );
    accepted.output.close();
  });
}

// The proxy: it reads the CONNECT, connects to the target it names, holds the 200 for strictly longer than ANSWER_DELAY_MS since it read
// the CONNECT, answers 200, and copies the bytes both ways.
class Proxy {
  constructor(tls, cert) {
    this.connects = [];
    this.heldMs = 0; // how long, on ChromeUtils.now(), the 200 was held after the CONNECT was read
    this.server = new Server(tls, cert, accepted => this.serve(accepted));
  }

  get port() {
    return this.server.port;
  }

  async serve(accepted) {
    const head = await readHead(accepted.input);
    const readAt = ChromeUtils.now();
    this.connects.push(head);
    const target = /^CONNECT ([^ :]+):(\d+) /.exec(head);
    Assert.ok(!!target, "a CONNECT: " + head);
    const upstream = socketTransportService.createTransport(
      [],
      "127.0.0.1",
      parseInt(target[2], 10),
      null,
      null
    );
    const upstreamInput = upstream.openInputStream(0, 0, 0);
    const upstreamOutput = upstream.openOutputStream(0, 0, 0);
    // eslint-disable-next-line mozilla/no-arbitrary-setTimeout
    await new Promise(resolve => setTimeout(resolve, ANSWER_DELAY_MS));
    // A timer may fire early: keep waiting until the hold is strictly longer than ANSWER_DELAY_MS.
    while (ChromeUtils.now() - readAt <= ANSWER_DELAY_MS) {
      // eslint-disable-next-line mozilla/no-arbitrary-setTimeout
      await new Promise(resolve => setTimeout(resolve, 1));
    }
    this.heldMs = ChromeUtils.now() - readAt;
    writeAll(accepted.output, "HTTP/1.1 200 Connection established\r\n\r\n");
    NetUtil.asyncCopy(accepted.input, upstreamOutput);
    NetUtil.asyncCopy(upstreamInput, accepted.output);
  }

  close() {
    this.server.close();
  }
}

class ProxyFilter {
  constructor(type, port, flags) {
    this.type = type;
    this.port = port;
    this.flags = flags;
    this.QueryInterface = ChromeUtils.generateQI(["nsIProtocolProxyFilter"]);
  }
  applyFilter(uri, pi, cb) {
    cb.onProxyFilterResult(
      pps.newProxyInfo(this.type, "localhost", this.port, "", "", this.flags, 1000, null)
    );
  }
}

function fetchThrough(url) {
  return new Promise(resolve => {
    const chan = NetUtil.newChannel({
      uri: url,
      loadUsingSystemPrincipal: true,
      contentPolicyType: Ci.nsIContentPolicy.TYPE_OTHER,
    }).QueryInterface(Ci.nsIHttpChannel);
    chan.asyncOpen({
      onStartRequest() {},
      onDataAvailable(request, stream, offset, count) {
        NetUtil.readInputStreamToString(stream, count);
      },
      onStopRequest(request, status) {
        resolve({ chan, status });
      },
      QueryInterface: ChromeUtils.generateQI([
        "nsIStreamListener",
        "nsIRequestObserver",
      ]),
    });
  });
}

// One request through a proxy of the session to an origin, and the timings the page reads for it.
async function timingsOf({ proxyType, originTls }) {
  const cert = await getCert();
  const site = startSite(originTls, cert);
  const proxy = new Proxy(proxyType == "https", cert);
  // Self-signed certificates, and the name "localhost": accepted for these two ports only.
  if (originTls) {
    certOverrideService.rememberValidityOverride("localhost", site.port, {}, cert, true);
  }
  if (proxyType == "https") {
    certOverrideService.rememberValidityOverride("localhost", proxy.port, {}, cert, true);
  }
  // The proxy of a session carries the flag that makes every origin a CONNECT, the plain-text ones too.
  const filter = new ProxyFilter(proxyType, proxy.port, Ci.nsIProxyInfo.ALWAYS_TUNNEL_VIA_PROXY);
  pps.registerFilter(filter, 10);

  let result;
  try {
    const { chan, status } = await fetchThrough(
      `${originTls ? "https" : "http"}://localhost:${site.port}/`
    );
    Assert.equal(status, Cr.NS_OK, "the request succeeds");
    Assert.equal(proxy.connects.length, 1, "through the proxy, with one CONNECT");
    const timed = chan.QueryInterface(Ci.nsITimedChannel);
    result = {
      heldMs: proxy.heldMs,
      connectStart: timed.connectStartTime,
      secureConnectionStart: timed.secureConnectionStartTime,
      connectEnd: timed.connectEndTime,
      requestStart: timed.requestStartTime,
    };
  } finally {
    pps.unregisterFilter(filter);
    proxy.close();
    site.close();
    if (originTls) {
      certOverrideService.clearValidityOverride("localhost", site.port, {});
    }
    if (proxyType == "https") {
      certOverrideService.clearValidityOverride("localhost", proxy.port, {});
    }
  }
  return result;
}

function checkTheTimeOfAUserWithNoProxy(t, originTls, what) {
  info(JSON.stringify(t));
  const D = ANSWER_DELAY_MS * 1000;
  Assert.greater(t.connectStart, 0, what + ": the connection has a start");
  Assert.greater(
    t.heldMs,
    ANSWER_DELAY_MS,
    what + ": the proxy held the 200 for longer than the delay"
  );
  Assert.greaterOrEqual(
    t.connectEnd - t.connectStart,
    D,
    what + ": the connection ends after the 200, not with the TCP connection to the proxy"
  );
  Assert.greaterOrEqual(
    t.requestStart - t.connectStart,
    D,
    what + ": the request begins after the 200, not with the CONNECT"
  );
  Assert.greaterOrEqual(
    t.requestStart,
    t.connectEnd,
    what + ": the request begins after the connection ends"
  );
  if (originTls) {
    Assert.greaterOrEqual(
      t.secureConnectionStart - t.connectStart,
      D,
      what + ": the handshake with the site starts after the 200, not when the connection is set up"
    );
    Assert.lessOrEqual(
      t.secureConnectionStart,
      t.connectEnd,
      what + ": and ends the connection"
    );
  } else {
    Assert.equal(
      t.secureConnectionStart,
      0,
      what + ": a plain-text origin has no handshake"
    );
  }
}

add_setup(() => {
  Services.prefs.setBoolPref("network.dns.native-is-localhost", true);
  // The site and the proxies are on localhost, and Mozilla does not proxy a loopback host unless this is set (the other tests of the
  // network code that go through a proxy on localhost set it too).
  Services.prefs.setBoolPref("network.proxy.allow_hijacking_localhost", true);
  registerCleanupFunction(() => {
    Services.prefs.clearUserPref("network.dns.native-is-localhost");
    Services.prefs.clearUserPref("network.proxy.allow_hijacking_localhost");
  });
});

add_task(async function plain_text_origin_through_an_http_proxy() {
  checkTheTimeOfAUserWithNoProxy(
    await timingsOf({ proxyType: "http", originTls: false }),
    false,
    "plain-text origin, http proxy"
  );
});

add_task(async function https_origin_through_an_http_proxy() {
  checkTheTimeOfAUserWithNoProxy(
    await timingsOf({ proxyType: "http", originTls: true }),
    true,
    "https origin, http proxy"
  );
});

add_task(async function plain_text_origin_through_an_https_proxy() {
  checkTheTimeOfAUserWithNoProxy(
    await timingsOf({ proxyType: "https", originTls: false }),
    false,
    "plain-text origin, https proxy"
  );
});

add_task(async function https_origin_through_an_https_proxy() {
  checkTheTimeOfAUserWithNoProxy(
    await timingsOf({ proxyType: "https", originTls: true }),
    true,
    "https origin, https proxy"
  );
});
