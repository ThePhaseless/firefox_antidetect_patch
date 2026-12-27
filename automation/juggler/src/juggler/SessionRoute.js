/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/**
 * The session's road out, as one module that two PROCESSES load.
 *
 * The browser loads it for its channel filter (NetworkObserver.js), which sends
 * every request of the session through the proxy that `Browser.setBrowserProxy`
 * or `BrowserContext.setProxy` declared. The pingsender background task loads
 * it too: at exit the browser starts `firefox --backgroundtask pingsender` to
 * deliver the shutdown pings, and that process has to leave by the same road
 * (B266). It used to be `pingsender[.exe]`, a separate executable that took its
 * road from the HOST - WinINet's system settings on Windows, libcurl's
 * environment on Linux - and so sent the ping from the machine's own address
 * while the session was behind a proxy. WinINet cannot even express a SOCKS5
 * proxy or SOCKS credentials, so no amount of arguments could have fixed it
 * there.
 *
 * So what turns a proxy record into a road lives here, once, and both
 * processes read the same lines: there is no second translation in the
 * background task that could drift from the browser's.
 */

/**
 * The proxy types whose credentials belong INSIDE the nsIProxyInfo.
 *
 * ⛔ THIS IS NOT A STYLE CHOICE, IT IS WHAT GECKO IMPLEMENTS, and reading it as
 * one is what took HTTP proxies out for seven releases.
 * `nsProtocolProxyService::NewProxyInfoWithAuth`
 * (netwerk/base/nsProtocolProxyService.cpp) refuses outright:
 *
 *     // We have only implemented username/password for SOCKS proxies.
 *     if ((!aUsername.IsEmpty() || !aPassword.IsEmpty()) &&
 *         !aType.LowerCaseEqualsASCII(kProxyType_SOCKS) &&
 *         !aType.LowerCaseEqualsASCII(kProxyType_SOCKS4)) {
 *       return NS_ERROR_NOT_IMPLEMENTED;
 *     }
 *
 * The two families are not two spellings of one idea. SOCKS authenticates
 * inside its own handshake (RFC 1929), so the credentials have to travel with
 * the endpoint and there is nowhere else to put them. HTTP authenticates with a
 * 407 challenge (RFC 7235), which arrives on the channel and is answered by
 * `promptAuth` in NetworkObserver.js, where the AUTH_PROXY branch reads these
 * same credentials back out of the registry
 * (TargetRegistry.js). So handing HTTP credentials to
 * the endpoint is not merely unsupported: it is the wrong mechanism, and the
 * right one was already wired and already working.
 *
 * One request has no such channel: the DoH request. TRRServiceChannel has no
 * auth provider, so its 407 would never be answered; it sends the
 * Proxy-Authorization of the nsIProxyInfo up front instead. So the proxy info of
 * the DoH request, and only that one, carries the header (see
 * proxyAuthorizationHeaderFor). A page gets none: its channel makes the first
 * request with no credentials, takes the 407 and answers the scheme the proxy
 * offers, as the retail Firefox does.
 */
const PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS = new Set(['socks', 'socks4']);

const UINT32_MAX = Math.pow(2, 32) - 1;

// The two nsIProxyInfo of each record, each built once (see newProxyInfoFor): the one of the pages, and the one of the DoH service channel.
const proxyInfoOfRecord = new WeakMap();
const dohProxyInfoOfRecord = new WeakMap();
// The page info of a literal address: the one of a road whose DoH answered, built at the first literal channel (see
// proxyInfoForChannel). It asks the engine what the first page info of the record asked, so it cannot be refused after it.
const literalProxyInfoOfRecord = new WeakMap();
// The outcome of the confirmation of the DoH of the road a record's page info was built with ('none', or undefined).
const dohOfRecord = new WeakMap();

/**
 * ONE expression of how a stored proxy record becomes an nsIProxyInfo.
 *
 * It is a function rather than a line inside the channel filter because two
 * callers need the same answer and only one of them used to ask. The filter
 * built the proxy info per channel; nothing built it when the proxy was SET. A
 * proxy this engine cannot express therefore reached the filter, threw there,
 * and the filter fell on to hand necko the DEFAULT proxy info, which is DIRECT.
 * The page then left over the host's own address, with no error raised
 * anywhere, which is the precise opposite of what asking for a proxy means.
 *
 * Throwing is the point of it. `setBrowserProxy` and `BrowserContext.setProxy`
 * call this while the command is still on the wire, so a proxy that cannot be
 * expressed refuses the command that asked for it instead of turning into a
 * silent leak one navigation later.
 *
 * A record has TWO proxy infos, and `forTheDoHServer` says which: the one every channel of the session gets, and the one of the
 * DoH service channel (the request for the DoH server itself). They differ in the flag of a SOCKS record (whether
 * the proxy is handed the NAME to resolve, TRANSPARENT_PROXY_RESOLVES_HOST), and, for an http or https proxy with credentials, in the
 * Proxy-Authorization header and in the connection isolation key (connectionIsolationKeyFor). The engine says, for each, by the rule it applies
 * everywhere (StealthRouteFor, netwerk/base/StealthRoute.h): Juggler names no server and derives no part of the road from the
 * type of the proxy or the family of the exit.
 */
export function newProxyInfoFor(proxy, forTheDoHServer = false, forALiteral = false) {
  // Built once, when the proxy is SET (that call throws for a record that cannot
  // be expressed, or that the engine cannot answer for). The channel filter asks
  // again for every request and gets the same object: a filter that threw would
  // end the request DIRECT, because necko skips a filter that throws, and no
  // request of a session behind a proxy may take that road.
  const cache = forTheDoHServer ? dohProxyInfoOfRecord : forALiteral ? literalProxyInfoOfRecord : proxyInfoOfRecord;
  let info = cache.get(proxy);
  if (!info) {
    info = buildProxyInfo(proxy, forTheDoHServer);
    cache.set(proxy, info);
  }
  return info;
}

// The service of the engine that answers where the name of a SOCKS record goes (nsIJugglerExitReflex). It throws when it is not
// there: a record whose answer is not known is refused, never guessed (a proxy info with a wrong flag either sends the proxy an
// address it refuses or makes the browser resolve a name it must not).
function exitReflexService() {
  const factory = Cc['@mozilla.org/juggler/exit-reflex;1'];
  if (!factory)
    throw new Error('the engine cannot say where the name of a SOCKS proxy goes: nsIJugglerExitReflex is not there');
  return factory.getService(Ci.nsIJugglerExitReflex);
}

// The one flag that depends on the road: a SOCKS record (socks5 or socks4) has TRANSPARENT_PROXY_RESOLVES_HOST exactly when the
// engine says the name goes to the proxy, for the entry that roadEntry (TrrPrefs.js) writes for the record, the same text the
// roads pref carries. An http or https record never asks and never has it: the CONNECT names the origin. The answer for the
// request of the DoH server is not the one for a page (an exit without IPv4 gets the DoH server by name, and a page by address).
// A malformed entry makes the engine throw, and so refuses the command.
function nameFlagFor(proxy, forTheDoHServer, doh) {
  if (!PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS.has(proxy.type))
    return 0;
  // Loaded where it is needed and not on top: the pingsender background task loads this module too, and for an http record it needs nothing of it.
  const { roadEntry } = ChromeUtils.importESModule('resource://gre/modules/juggler/TrrPrefs.js');
  const goes = exitReflexService().nameGoesToTheProxy(roadEntry(proxy, proxy.road, doh), !!forTheDoHServer);
  return goes === true ? Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST : 0;
}

// The preemptive Proxy-Authorization of the DoH request through an http/https proxy with credentials:
// Basic over the UTF-8 bytes of user:pass. Empty for every other request: Mozilla applies the header
// of a proxy info to the channel of a page before its first request when the proxy is of type https
// (nsHttpChannelAuthProvider::SetAuthorizationHeader), so a page would send Basic before the proxy
// has said which scheme it offers, and the retail sends nothing there and answers the 407 with the
// scheme offered. Empty also for SOCKS (its credentials travel in the handshake) and for a proxy with
// no credentials.
function proxyAuthorizationHeaderFor(proxy, forTheDoHServer) {
  if (!forTheDoHServer || PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS.has(proxy.type))
    return '';
  if (!proxy.username && !proxy.password)
    return '';
  const bytes = new TextEncoder().encode((proxy.username || '') + ':' + (proxy.password || ''));
  return 'Basic ' + btoa(String.fromCharCode(...bytes));
}

// The connection isolation key of an http/https proxy with credentials: the
// SHA-256 of user NUL pass, in hex. The connection hash key of a tunnel has the
// proxy's host and port but not the Proxy-Authorization header, so without this
// two contexts behind one endpoint with two credentials would share a tunnel
// (and one's DoH names would leave under the other's credentials). The digest
// only: the credentials never reach the key, a log or a return value.
//
// The proxy info of the DoH server gets a key of its own: the SHA-256 of that
// digest, NUL and "doh", in hex. The hash key of a connection info holds the key
// but not the Proxy-Authorization header, so a connection info of the DoH server
// whose proxy info holds the header and one whose proxy info holds none (the
// proxy info of a page) would sit in one entry, and a CONNECT written for the
// entry from the connection info that has no header (DnsAndConnectSocket.cpp:709
// and :739, a NullHttpTransaction of ent->mConnInfo) would go out without it and be
// answered 407. With a key of its own the DoH server's connections sit in an
// entry no connection info without the header can join, so every CONNECT of that
// entry takes the header from the connection info of the entry
// (StealthDohConnectAuthorization). The page sees none of it.
function connectionIsolationKeyFor(proxy, forTheDoHServer) {
  if (PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS.has(proxy.type))
    return '';
  if (!proxy.username && !proxy.password)
    return '';
  const digestOf = bytes => {
    const hasher = Cc['@mozilla.org/security/hash;1'].createInstance(Ci.nsICryptoHash);
    hasher.init(Ci.nsICryptoHash.SHA256);
    hasher.update(bytes, bytes.length);
    return Array.from(hasher.finish(false), c => c.charCodeAt(0).toString(16).padStart(2, '0')).join('');
  };
  const ofTheCredentials = digestOf(new TextEncoder().encode((proxy.username || '') + '\0' + (proxy.password || '')));
  return forTheDoHServer ? digestOf(new TextEncoder().encode(ofTheCredentials + '\0doh')) : ofTheCredentials;
}

// The one flag the session sets: a SOCKS5 proxy whose road says the UDP of its exit is the one of its TCP (`exit.udp` is `whole`)
// carries the UDP of a PeerConnection and of HTTP/3 (the engine reads it, PcUdpProxy). `none` is no flag, and the engine treats
// the proxy as a router that drops UDP, never as a way out around it.
function udpFlagFor(proxy) {
  return proxy.type === 'socks' && proxy.road.exit.udp === 'whole' ? Ci.nsIProxyInfo.CARRIES_COHERENT_UDP : 0;
}

// An http or https proxy of the session gets the tunnel flag (ALWAYS_TUNNEL_VIA_PROXY, which necko turns into RESOLVE_ALWAYS_TUNNEL and
// the connection info into a CONNECT) for a plain-text http:// request only where its road says the proxy accepts the CONNECT to port 80
// (`forms.port_80` is `accepted`). Anywhere else (the
// form refused or not measured, no `forms`, no road) there is no flag, and necko sends the GET in the absolute form of Mozilla, as the
// retail does, so a proxy that refuses the CONNECT outside port 443 serves the page. Requests to https:// are tunnels whatever the flag
// says. SOCKS tunnels by nature and takes no flag.
function tunnelFlagFor(proxy) {
  if (proxy.type !== 'http' && proxy.type !== 'https')
    return 0;
  return proxy.road?.forms?.port_80 === 'accepted' ? Ci.nsIProxyInfo.ALWAYS_TUNNEL_VIA_PROXY : 0;
}

function buildProxyInfo(proxy, forTheDoHServer, doh) {
  const carriesOwnCredentials = PROXY_TYPES_THAT_CARRY_THEIR_OWN_CREDENTIALS.has(proxy.type);
  const protocolProxyService = Cc['@mozilla.org/network/protocol-proxy-service;1'].getService();
  return protocolProxyService.newProxyInfoWithAuth(
      proxy.type,
      proxy.host,
      proxy.port,
      carriesOwnCredentials ? (proxy.username || '') : '',
      carriesOwnCredentials ? (proxy.password || '') : '',
      proxyAuthorizationHeaderFor(proxy, forTheDoHServer), /* aProxyAuthorizationHeader: the DoH request only */
      connectionIsolationKeyFor(proxy, forTheDoHServer), /* aConnectionIsolationKey: its own for the DoH server's proxy info */
      udpFlagFor(proxy) | tunnelFlagFor(proxy) | nameFlagFor(proxy, forTheDoHServer, doh), /* aFlags: the UDP flag of a SOCKS5, the tunnel flag of an http/https proxy whose road accepts the CONNECT to port 80, the name flag the engine decides for a SOCKS proxy */
      UINT32_MAX, /* aFailoverTimeout */
      null, /* failover proxy */
  );
}

/**
 * Whether `road` is a road the engine accepts, and the throw that refuses the command that brought it when it is not: the same
 * rule as the reader of the roads pref (StealthRoadFrom, netwerk/base/StealthRoute.h), so the pref never carries an entry that
 * reader calls malformed. A road has at least one family (`exit.v4`, or `exit.v6` as the address of the exit) and nothing else is
 * asked: a road of a proxy whose forms are all `unmeasured` (or `refused`, which the wire need not tell apart) is the road nothing
 * was measured on, it is valid, and the engine sends the NAME to the proxy, as the retail Firefox does. The forms of the direct
 * line count for nothing. `exit.v6` is null or the IPv6 address of the exit (isTheIPv6AddressOfTheExit).
 */
function assertRoad(road) {
  if (!road || !road.forms || !road.exit)
    throw new Error('the road is missing');
  if (road.exit.v6 !== null && !isTheIPv6AddressOfTheExit(road.exit.v6))
    throw new Error('the IPv6 of the exit is not the address of an exit: it is neither null nor an IPv6 address that is not the unspecified one, the loopback nor an IPv4-mapped one');
  if (!road.exit.v4 && road.exit.v6 === null)
    throw new Error('a road with no family: the exit has neither IPv4 nor IPv6');
}

/**
 * The rule of the address of an exit that the reader of the roads pref applies to the token `v6:<address>` (StealthRoadParseV6Address,
 * netwerk/base/StealthRoute.cpp), written the same here so a road that passes assertRoad is an entry that reader reads: an IPv6
 * address in text (hex digits, ":" and a dotted IPv4 tail), at most one "::", eight groups, which is not the unspecified address,
 * the loopback nor an IPv4-mapped one. A text that is not a string is not one.
 */
function isTheIPv6AddressOfTheExit(text) {
  if (typeof text !== 'string' || !/^[0-9a-fA-F:.]+$/.test(text))
    return false;
  const sides = text.split('::');
  if (sides.length > 2)
    return false;
  const groupsOf = side => side === '' ? [] : side.split(':');
  const head = groupsOf(sides[0]);
  const tail = sides.length === 2 ? groupsOf(sides[1]) : [];
  // The dotted IPv4 tail stands for the last two groups.
  const last = sides.length === 2 ? tail : head;
  if (last.length && last[last.length - 1].includes('.')) {
    const octets = last.pop().split('.');
    if (octets.length !== 4 || !octets.every(o => /^[0-9]{1,3}$/.test(o) && Number(o) <= 255))
      return false;
    last.push(((Number(octets[0]) << 8) | Number(octets[1])).toString(16), ((Number(octets[2]) << 8) | Number(octets[3])).toString(16));
  }
  const given = head.concat(tail);
  if (!given.every(g => /^[0-9a-fA-F]{1,4}$/.test(g)))
    return false;
  // "::" stands for at least one group of zeros.
  if (sides.length === 2 ? given.length > 7 : given.length !== 8)
    return false;
  const groups = sides.length === 2
    ? head.concat(new Array(8 - given.length).fill('0'), tail)
    : head;
  const value = groups.map(g => parseInt(g, 16));
  const zeros = n => value.slice(0, n).every(v => v === 0);
  if (zeros(8))
    return false;  // the unspecified address
  if (zeros(7) && value[7] === 1)
    return false;  // the loopback
  if (zeros(5) && value[5] === 0xffff)
    return false;  // an IPv4-mapped address
  return true;
}

/**
 * The ONE place where a road becomes what the engine runs on. From the road of a record it takes both proxy infos (the flags
 * of newProxyInfoFor come from `proxy.road`) and the roads pref (TrrPrefs.js, from the same `proxy.road`), so the two never say
 * different things.
 *
 * `browserProxy` is the proxy record of the browser or null, and `browserRoad` its road (the direct line when there is no proxy;
 * null before the first command has decided it). `contexts` is every context with a proxy of its own, live or ended, as
 * {userContextId, proxy, doh}. `browserDoH` and each `doh` are the outcome of the confirmation of the DoH of that road (`undefined` or
 * 'none'), carried to the roads pref and decided by nothing here. A road that is refused (assertRoad), or a proxy that cannot be expressed, throws before any pref is
 * written; a pref that cannot be written throws with the prefs back as they were. The caller then restores what it stored.
 */
export function deriveRoad(browserProxy, browserRoad, contexts, prefs = Services.prefs, browserDoH = undefined) {
  // Loaded here and not on top: the pingsender background task loads this module and never derives a road (it asks for
  // the proxy info of a record, which loads TrrPrefs.js for a SOCKS one: nameFlagFor).
  const { syncTrrPrefs } = ChromeUtils.importESModule('resource://gre/modules/juggler/TrrPrefs.js');
  if (browserRoad)
    assertRoad(browserRoad);
  // Both proxy infos of every record, so that a record the engine cannot answer for refuses its command here, before any pref is
  // written, and the filter never builds one while it answers a channel.
  if (browserProxy) {
    newProxyInfoFor(browserProxy);
    newProxyInfoFor(browserProxy, true);
  }
  const own = [...contexts].filter(context => context && context.proxy);
  for (const { proxy } of own) {
    assertRoad(proxy.road);
    newProxyInfoFor(proxy);
    newProxyInfoFor(proxy, true);
  }
  // The flag of the page info of a SOCKS record is read from the same entry the roads pref carries, so it follows the outcome of the
  // confirmation of the DoH of its road: built before any pref is written, taken only once they are.
  const reborn = [...(browserProxy ? [{ proxy: browserProxy, doh: browserDoH }] : []), ...own]
      .filter(({ proxy, doh }) => dohOfRecord.get(proxy) !== doh)
      .map(({ proxy, doh }) => ({ proxy, doh, info: buildProxyInfo(proxy, false, doh) }));
  syncTrrPrefs(browserProxy, browserRoad, own, prefs, browserDoH);
  for (const { proxy, doh, info } of reborn) {
    proxyInfoOfRecord.set(proxy, info);
    dohOfRecord.set(proxy, doh);
  }
}

/**
 * The ONE rule that says which of the two proxy infos of a record a channel gets: the DoH service channel (the request for the DoH
 * server itself, the channel's own fact, nsIHttpChannelInternal.isTRRServiceChannel) gets the one built for the DoH server, every other
 * channel the one built for a page. Whoever answers a proxy filter asks this, in every process that has a filter: the browser's filter
 * (NetworkObserver.js) and the one of the pingsender background task (StealthPingsenderRoute.sys.mjs). A filter of its own that
 * handed one object to every channel left the DoH channel of the task without the Proxy-Authorization of its proxy: the proxy
 * answered 407 and the resolver went round TRR-only until the task was closed.
 * The infos of a name and of the DoH server are made when the record is SET (newProxyInfoFor); the one of a literal at its first channel.
 */
export function proxyInfoForChannel(proxy, channel) {
  const forTheDoHServer = channel instanceof Ci.nsIHttpChannelInternal && channel.isTRRServiceChannel;
  return newProxyInfoFor(proxy, forTheDoHServer, !forTheDoHServer && isLiteralAddress(channel));
}

// Whether the host of the channel is an address written in the URL: an IPv6 literal has ':' and the URL parser writes every form of an
// IPv4 literal as four decimal numbers. Such a destination needs no lookup, so the outcome of the confirmation of the DoH of its road
// does not change where it goes (StealthRouteFor, kAddress).
function isLiteralAddress(channel) {
  const host = channel?.URI?.asciiHost ?? '';
  return host.includes(':') || /^\d+\.\d+\.\d+\.\d+$/.test(host);
}

/**
 * The record that applies to a request for `host`: `record` itself, or null
 * when one of its `bypass` suffixes matches and the request takes the default
 * road. The one place the bypass rule is written; the browser's filter and the
 * pingsender background task both ask it.
 */
export function proxyForHost(record, host) {
  if (!record || record.bypass.some(domainSuffix => host.endsWith(domainSuffix)))
    return null;
  return record;
}

/**
 * The answer to the challenge of an HTTP proxy, the one rule: the credentials of the record the request leaves by, for a
 * PROXY challenge, and nothing for anything else. A challenge that already failed once is refused rather than retried with the
 * same words. Whoever answers a 407 asks this: `promptAuth` of a request in NetworkObserver.js, with a page or without one, and
 * `proxyAuthCallbacks` below. `proxy` is the record (`getProxyInfo`, `proxyForHost`), or null when the request goes direct.
 * Returns true when `authInfo` now carries the credentials.
 */
export function answerProxyChallenge(proxy, authInfo) {
  if (!(authInfo.flags & Ci.nsIAuthInformation.AUTH_PROXY))
    return false;
  if (authInfo.flags & Ci.nsIAuthInformation.PREVIOUS_FAILED)
    return false;
  if (!proxy || !proxy.username)
    return false;
  authInfo.username = proxy.username;
  authInfo.password = proxy.password || '';
  return true;
}

/**
 * The callbacks that answer an HTTP proxy's 407 for a request that has no
 * channel of the browser's network: the pingsender background task.
 *
 * In the browser the same answer comes from `promptAuth` in NetworkObserver.js,
 * through `answerProxyChallenge` above. A ping has no NetworkObserver, so it gets
 * these callbacks. A SOCKS proxy never asks, because its credentials travel
 * inside the nsIProxyInfo (see above).
 */
export function proxyAuthCallbacks(proxy) {
  const prompt = {
    QueryInterface: ChromeUtils.generateQI([Ci.nsIInterfaceRequestor, Ci.nsIAuthPrompt2]),
    getInterface(iid) {
      if (iid.equals(Ci.nsIAuthPrompt2))
        return prompt;
      throw Components.Exception('', Cr.NS_ERROR_NO_INTERFACE);
    },
    promptAuth(channel, level, authInfo) {
      return answerProxyChallenge(proxy, authInfo);
    },
    asyncPromptAuth(channel, callback, context, level, authInfo) {
      let cancelled = false;
      Promise.resolve().then(() => {
        if (cancelled)
          return;
        if (prompt.promptAuth(channel, level, authInfo))
          callback.onAuthAvailable(context, authInfo);
        else
          callback.onAuthCancelled(context, true);
      });
      return {
        QueryInterface: ChromeUtils.generateQI([Ci.nsICancelable]),
        cancel: () => {
          cancelled = true;
          callback.onAuthCancelled(context, false);
        },
      };
    },
  };
  return prompt;
}
