/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/**
 * The DoH state of the session and the registry of its roads, derived from the
 * proxies and the roads the engine received.
 *
 * Behind a proxy the browser resolves names itself, over DoH through the same
 * proxy as the page, and the host's resolver is never asked. WHICH lookups take
 * that road is decided by the engine's resolver hook, per lookup, by the user
 * context of the lookup: a context with a proxy resolves over DoH (fail-closed),
 * a context without resolves natively. The DoH service itself stays in mode 0:
 * no global network.trr.mode is written for a proxy (see below for a value left
 * by an older version). The PROVIDER is not the engine's: the core declares
 * network.trr.uri and network.trr.bootstrapAddr as user prefs, and the engine
 * neither writes nor clears them.
 *
 * The Juggler publishes the roads in ONE transport pref, network.trr.stealth.roads
 * (its reader is StealthRoadFrom, netwerk/base/StealthRoute.h):
 *
 *     value = entry *(";" entry)
 *     entry = key "=" token *("," token)
 *     key   = "*" | the userContextId, decimal
 *     token = http | socks4 | socks5      the TYPE of the proxy, at most one per entry
 *           | name | address              the forms the proxy accepts
 *           | v4                         the exit has IPv4
 *           | v6:<address>               the exit has IPv6, and this is its address
 *           | doh-none                    the DoH of the road did not answer its confirmation
 *
 * `*` is the road of the browser (the launch), every context without a proxy of
 * its own takes it; a decimal id is the road of a context with a proxy of its
 * own (0 is the default context). An entry WITH a type is a proxied road; one
 * WITHOUT a type is the direct line (Browser.setNoBrowserProxy). The type comes
 * from the proxy (http and https: http; socks: socks5; socks4: socks4); the forms
 * come from `road.forms` (a token for `accepted`, none for `refused` and
 * `unmeasured`); `v4` and `v6:<address>` from `road.exit` (`v6` is the address
 * the core measured, or null for an exit with no IPv6: no token). The UDP of the
 * exit is no token: the datagrams follow the flag of the proxy info. A typed entry with no form token (every form `refused` or
 * `unmeasured`) is valid: it is the road nothing was measured on, and the
 * engine sends the NAME to the proxy, as the retail Firefox does. Only an entry
 * with no family is refused. The order is fixed (`*` first, then the ids
 * ascending; in an entry: type, name, address, v4, v6, doh-none), so equal
 * states give equal strings.
 * `doh-none` is the one token that is not a fact of the road the client measured: it is the outcome of the confirmation of the
 * DoH of THAT road (nsIJugglerExitReflex.confirmTheDoHOfAContext, as Mozilla confirms its DoH in mode 2), written when the DoH
 * did not answer. At most once per entry, last, and only on an entry with a type (on the direct line it is not written: no proxy,
 * no DoH through it). No token is "confirmed", "not applicable" or "not yet tried": the state of before, byte for byte. The
 * token belongs to the road, so it goes when the road changes (a new proxy, no proxy), and it stays with the entry of a context
 * that ended (GoneContexts keeps its road). The caller carries it: `browserDoH` for the entry `*`, the `doh` field of each context
 * ({userContextId, proxy, doh}), each `undefined` or `'none'`; the engine reads the entry and decides for the road with the name.
 * An entry exists for the browser once a command decided its road, and for every
 * context with a proxy of its own, live or ended (GoneContexts keeps the record
 * of an ended context, and its entry stays). No entry at all: the pref has no
 * user value.
 *
 * ONE function, syncTrrPrefs, recomputes the whole state from the registry
 * (the road of the browser and the proxy of every context, live or ended, with its
 * userContextId) and SessionRoute.deriveRoad calls it, as TargetRegistry asks
 * it at each event that changes the registry. At least one proxy: user values
 * for the two prefs below (excluded-domains, roads). No
 * proxy: excluded-domains is cleared and the browser
 * is retail without proxy; roads still carries the direct entry of the browser
 * once its road is decided.
 *
 * Turning DoH on while network.trr.uri is empty (a build run by hand, no
 * declaration from the core) throws before any write, and the command that
 * changed the set is refused. A write that fails half way is rolled back to the
 * values the two prefs had, then the error is rethrown: the caller restores
 * the previous state, and the pref still says what the registry says.
 *
 * Order of the writes: turning on or changing (at least one proxy), roads goes
 * LAST (the names that lookups of a proxied context must not send over DoH are in
 * place before the pref says the context is proxied, and so is the family of its
 * exit, which the same entry carries); with no proxy, roads goes FIRST, then the
 * rest is cleared. Only a pref whose value changes is written, so a call with
 * the same state is silent.
 *
 * A leftover network.trr.mode: earlier versions of the engine wrote mode 3 as a
 * user value while a proxy existed. A profile that carries it from such a
 * session would send EVERY lookup over DoH, contexts without a proxy included,
 * and the resolver hook would never be asked. On each sync, a user value of
 * exactly 3 is cleared when the provider is the core's (network.trr.uri is not
 * empty); any other value of the pref is somebody else's and is left
 * alone. Nothing else in the Juggler writes network.trr.mode.
 *
 * Ordering towards the socket process (where the lookups run): a pref set in
 * the parent reaches it as a PreferenceUpdate message on the PSocketProcess
 * channel (nsIOService::NotifySocketProcessPrefsChanged, prefix "network.trr.",
 * called synchronously by the pref set). Name resolution of a socket-process
 * transaction (PHttpTransaction, PDNSRequest) goes over the same channel, which
 * is in order, so a lookup started after the Juggler wrote the prefs cannot
 * overtake them on the wire. The only slack is inside the socket process, where
 * the update is applied on its main thread and a transaction starts on the
 * socket thread: microseconds, against the milliseconds the client needs to open
 * the first page after the command. No sync point is added.
 *
 * Known limit: a name the system resolver already answered before a context
 * proxy arrived stays in the DNS cache (nsHostResolver, not cleared by this
 * module) and is served from there until its TTL ends.
 */

// The value earlier versions wrote to network.trr.mode while a proxy existed.
const LEGACY_MODE = 3;
const MODE_PREF = 'network.trr.mode';
const ROADS_PREF = 'network.trr.stealth.roads';

// The ASCII (punycode, lowercase) form of a host name, the form the DNS suffix
// match of the excluded-domains list compares against. The platform's URL
// parser does the IDNA conversion; when it refuses the name the lowercased name
// is kept.
function asciiName(name) {
  if (/[\s/\\?#@%]/.test(name))
    return name;
  try {
    const host = new URL('http://' + name).hostname.toLowerCase();
    return host || name;
  } catch (e) {
    return name;
  }
}

// A host that is not a name: an IPv4 literal (dotted, or one number) or an IPv6
// literal, with or without brackets. A proxy given by IP needs no exclusion:
// there is no name to resolve. A name is written in its ASCII form, lowercase,
// without the trailing dot of a fully qualified name.
function nameOf(host) {
  const bare = String(host || '').trim().replace(/^\[|\]$/g, '').toLowerCase();
  if (!bare || bare.includes(':') || /^[0-9.]+$/.test(bare) || /^0x[0-9a-f.x]+$/.test(bare))
    return '';
  const name = asciiName(bare).replace(/\.+$/, '');
  if (!name || /^[0-9.]+$/.test(name))
    return '';
  return name;
}

// The proxy type of the Juggler protocol, and the type token of the pref it gives.
const TYPE_TOKENS = { http: 'http', https: 'http', socks: 'socks5', socks4: 'socks4' };

/**
 * The entry of one road, without its key: the tokens in the fixed order. `proxy`
 * is the proxy record of the road, null for the direct line; `road` is the road
 * of the protocol (forms, exit). `doh` is the outcome of the confirmation of the
 * DoH of the road: 'none' (it did not answer) writes the last token, `doh-none`,
 * for a road with a proxy; anything else, or the direct line, writes no token and
 * the text is the one there was before the argument existed.
 */
export function roadEntry(proxy, road, doh) {
  const tokens = [];
  if (proxy) {
    const type = TYPE_TOKENS[proxy.type];
    if (!type)
      throw new Error(`proxy type ${proxy.type} has no road`);
    tokens.push(type);
  }
  if (road.forms.name === 'accepted')
    tokens.push('name');
  if (road.forms.address === 'accepted')
    tokens.push('address');
  if (road.exit.v4)
    tokens.push('v4');
  if (typeof road.exit.v6 === 'string')
    tokens.push(`v6:${road.exit.v6}`);
  if (proxy && doh === 'none')
    tokens.push('doh-none');
  return tokens.join(',');
}

/**
 * The value of the roads pref: the entry `*` of the browser once its road is
 * known (`browserRoad`; `browserProxy` is its proxy, null for the direct line),
 * then one entry per context with a proxy of its own, ascending, once each.
 * `contexts` is any iterable of {userContextId, proxy, doh}, the proxy carrying its
 * `road`, `doh` the outcome of the confirmation of its DoH (`undefined` or 'none');
 * `browserDoH` is the same for the browser. Empty string: no entry.
 */
export function roadsFor(browserProxy, browserRoad, contexts, browserDoH) {
  const entries = new Map();
  for (const context of contexts) {
    if (context && context.proxy && !entries.has(context.userContextId))
      entries.set(context.userContextId, roadEntry(context.proxy, context.proxy.road, context.doh));
  }
  const ids = [...entries.keys()].sort((a, b) => a - b);
  return (browserRoad ? [`*=${roadEntry(browserProxy, browserRoad, browserDoH)}`] : [])
      .concat(ids.map(id => `${id}=${entries.get(id)}`))
      .join(';');
}

/**
 * The state for the roads of the registry: {proxied, roads, writes}. `proxied` is
 * true when at least one proxy is present (the browser's or a context's); `roads`
 * is the value of the roads pref, empty when no road is known; `writes` is
 * [name, value] of the prefs to hold while a proxy is present, in the order they
 * are written (excluded-domains, roads last), and empty with
 * no proxy.
 */
export function trrStateFor(browserProxy, browserRoad, contexts, browserDoH) {
  const roads = roadsFor(browserProxy, browserRoad, contexts, browserDoH);
  const present = [browserProxy, ...[...contexts].map(context => context && context.proxy)].filter(Boolean);
  if (!present.length)
    return { proxied: false, roads, writes: [] };
  const names = [...new Set(present.map(proxy => nameOf(proxy.host)).filter(Boolean))].sort();
  return {
    proxied: true,
    roads,
    writes: [
      ['network.trr.excluded-domains', names.join(',')],
      [ROADS_PREF, roads],
    ],
  };
}

// The two prefs of the engine, roads first (the order a turn-off clears them in), each with a value of the kind it holds.
const ALL_PREFS = [
  [ROADS_PREF, ''],
  ['network.trr.excluded-domains', ''],
];

function readUserValue(prefs, name, value) {
  if (!prefs.prefHasUserValue(name))
    return undefined;
  if (typeof value === 'number')
    return prefs.getIntPref(name);
  if (typeof value === 'boolean')
    return prefs.getBoolPref(name);
  return prefs.getStringPref(name);
}

function writeUserValue(prefs, name, value) {
  if (typeof value === 'number')
    prefs.setIntPref(name, value);
  else if (typeof value === 'boolean')
    prefs.setBoolPref(name, value);
  else
    prefs.setStringPref(name, value);
}

function writeIfChanged(prefs, name, value) {
  if (readUserValue(prefs, name, value) !== value)
    writeUserValue(prefs, name, value);
}

// Back to the values the two prefs had (undefined = no user value), roads
// first. Best effort: the error that matters is the one that started the roll
// back.
function rollBack(prefs, before) {
  for (const [name, kind, value] of before) {
    try {
      if (value === undefined) {
        if (prefs.prefHasUserValue(name))
          prefs.clearUserPref(name);
      } else if (readUserValue(prefs, name, kind) !== value) {
        writeUserValue(prefs, name, value);
      }
    } catch (e) {}
  }
}

// The core declared a DoH resolver (network.trr.uri is not empty).
function providerDeclared(prefs) {
  return !!prefs.getStringPref('network.trr.uri', '');
}

/**
 * Brings the prefs to the state of the registry: `browserProxy` (the
 * browser-wide record or null), `browserRoad` (its road, null before the first
 * command) and `contexts` (iterable of {userContextId, proxy}, one per context
 * with a proxy, live or ended), each with its `doh`; `browserDoH` is the one of
 * the browser (see the grammar on top: both are the token `doh-none` of an entry).
 * Idempotent. Throws when a pref cannot be written; the two prefs are then back
 * at their values before the call, and the caller refuses the command that changed
 * the set.
 */
export function syncTrrPrefs(browserProxy, browserRoad, contexts, prefs = Services.prefs, browserDoH = undefined) {
  // A mode 3 left by an earlier version of the engine: see the note on top.
  if (providerDeclared(prefs) && prefs.prefHasUserValue(MODE_PREF) &&
      prefs.getIntPref(MODE_PREF) === LEGACY_MODE)
    prefs.clearUserPref(MODE_PREF);
  const { proxied, roads, writes } = trrStateFor(browserProxy, browserRoad, contexts, browserDoH);
  // The provider is the core's declaration. Without it DoH resolves nothing.
  if (proxied && !providerDeclared(prefs))
    throw new Error('DoH needs a resolver: network.trr.uri is empty, and the core declares it in the profile');
  const before = ALL_PREFS.map(([name, kind]) => [name, kind, readUserValue(prefs, name, kind)]);
  const clear = name => {
    if (prefs.prefHasUserValue(name))
      prefs.clearUserPref(name);
  };
  try {
    if (!proxied) {
      // Roads first: lookups go native before the rest is taken away. The provider stays.
      if (roads)
        writeIfChanged(prefs, ROADS_PREF, roads);
      else
        clear(ROADS_PREF);
      clear('network.trr.excluded-domains');
      return;
    }
    for (const [name, value] of writes)
      writeIfChanged(prefs, name, value);
  } catch (e) {
    rollBack(prefs, before);
    throw e;
  }
}
