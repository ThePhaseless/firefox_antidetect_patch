/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Browser.applyPersonaLive: the values of the persona that change while the browser runs reach the browser in ONE task.
// Which values: the time zone and the two languages (language of the pages, language of Firefox), the processors, the seed
// of the canvas noise, the time the media devices take to be listed, the disk quota, reduced motion, reduced transparency
// and the voices of the speech synthesis. The keyboard and the position never come here: the keyboard is the client's, and
// the position has its own command (Browser.setGeolocationOverride).
//
// The message is internal: Playwright does not expose it, a page cannot call it, and it raises no event of its own. What a
// page reads changes the way it changes in a retail Firefox whose user changed the system: the fields of the contexts
// (BrowserContext.setTimezoneOverride / setLanguageOverride, the setters the protocol has always had) and the prefs the
// engine already reads at every use (or whose observer the retail has: ui.prefers*).
//
// THE CLOSED TABLE. Name -> type and domain, in LIVE_PREFS. Any other name is refused, with nothing written: every
// `zoom.stealth.*` pref is `mirror: always`, so a constant of the persona written while the browser runs would be read by
// a page at once. A value of another type, or out of its domain, is refused too: the engine reads these prefs without
// asking whether they make sense (hw_seed <= 0 would switch the whole engine off, StealthEngineActive).
//
// ALL OR NOTHING. Everything is checked before anything is written. A write that fails puts the prefs back, in the
// opposite order, and then the fields of the contexts, as syncTrrPrefs (TrrPrefs.js) does for its three prefs.

// In the order they are written. Each entry: the name and its spec {type, ...domain}.
//  - juggler.timezone.override  the session's zone (intl/locale/StealthSessionPrefs.cpp, OrSessionTimezone): the floor
//    under every context that has no zone of its own. An IANA zone ICU opens, never anything else: a zone it cannot open
//    resolves to the MACHINE's zone (js/src/vm/DateTime.cpp), so the pref would hand the host's.
//  - juggler.locale.override    the session's Accept-Language list (OrSessionLanguage): the floor and the seed of every
//    new top BrowsingContext (BrowsingContext::Attach).
//  - intl.locale.requested      the language of Firefox (LocaleService::RequestedLocalesChanged, an observer).
//  - intl.accept_languages      the header of requests with no BrowsingContext (nsHttpHandler.cpp) and the cache of
//    navigator.languages. It raises NO event of its own in the engine: `languagechange` comes from the field of the
//    context (BrowsingContext::DidSet(LanguageOverride)), once, and only if the list changed. That is why the prefs are
//    written BEFORE the fields: the handler of the event reads the new header, and the new floors.
//  - zoom.stealth.hw_concurrency, fpp.hw_seed, media.enumeration_ms: read at every use by the engine
//    (RuntimeService.cpp ClampedHardwareConcurrency, the canvas noise of WebGL, StealthMediaEnumeration.h).
//  - zoom.stealth.storage.disk_capacity_kib: the quota manager computes its limit again when the pref changes
//    (dom/quota/StealthDiskCapacity.h).
//  - ui.prefersReducedMotion, ui.prefersReducedTransparency: read by LookAndFeel at every use, with the retail's own
//    observer (nsXPLookAndFeel.cpp OnPrefChanged): matchMedia changes and says so.
//  - zoom.stealth.voices.list   the voices of the main process's registry, as SAPI's (dom/media/webspeech/synth/stealth/
//    StealthSpeechService.cpp). The pref callback runs in the main process: the service keeps the voices both lists share,
//    RemoveVoice for the rest of the old one, AddVoice for the rest of the new one, then ONE NotifyVoicesChanged, Mozilla's
//    own series (a retail Firefox says it when the voices of the system change). Each content process gets Mozilla's own
//    messages (VoiceRemoved, VoiceAdded, NotifyVoicesChanged) and says `voiceschanged` from them; no message of ours.
//  - zoom.stealth.webgl.persona the GPU a page reads (renderer, vendor, int_params) as ONE pref: one write is one message
//    to each content process, and the reader takes the three under one lock, so no reading sees a renderer of one GPU
//    with the parameters of another (dom/canvas/StealthWebGLParams.cpp).
export const LIVE_PREFS = [
  ['juggler.timezone.override', { type: 'string', domain: 'zone' }],
  ['juggler.locale.override', { type: 'string', domain: 'list' }],
  ['intl.locale.requested', { type: 'string', domain: 'list' }],
  ['intl.accept_languages', { type: 'string', domain: 'list' }],
  ['zoom.stealth.hw_concurrency', { type: 'int', min: 1, max: 1024 }],
  ['zoom.stealth.fpp.hw_seed', { type: 'int', min: 1, max: 2147483647 }],
  ['zoom.stealth.media.enumeration_ms', { type: 'int', min: 0, max: 600000 }],
  ['zoom.stealth.storage.disk_capacity_kib', { type: 'int', min: 10240, max: 2147483647 }],  // from a quota of 1 MB up
  ['ui.prefersReducedMotion', { type: 'int', min: 0, max: 1 }],
  ['ui.prefersReducedTransparency', { type: 'int', min: 0, max: 1 }],
  ['zoom.stealth.voices.list', { type: 'string', domain: 'voices' }],
  ['zoom.stealth.webgl.persona', { type: 'string', domain: 'webgl' }],
];

const NAME = 'Browser.applyPersonaLive';

function refuse(message) {
  return new Error(`${NAME}: ${message}`);
}

function isText(value) {
  return typeof value === 'string' && value.trim() !== '' && !/[\u0000-\u001f\u007f]/.test(value);
}

// "NAME|LANG|D|L" entries separated by commas (dom/media/webspeech/synth/stealth/StealthSpeechService.cpp). D is 0 and L is 1:
// SAPI adds every voice with localService true and none as the default (SapiService.cpp RegisterVoices, `registry->AddVoice(
// this, uri, description, locale, true, true)`), so no retail Windows has another voice, and a list that says it is a machine
// that does not exist.
function isVoices(value) {
  if (!isText(value))
    return false;
  const entries = value.split(',').map(entry => entry.trim()).filter(Boolean);
  return entries.length > 0 && entries.every(entry => /^[^|,]+\|[^|,]+\|0\|1$/.test(entry));
}

// The GPU a page reads: three lines `renderer=<text>`, `vendor=<text>`, `int_params=ENUM|value,ENUM|value`, each key once and
// no other (dom/canvas/StealthWebGLParams.cpp parses the same text).
function isWebglPersona(value) {
  if (typeof value !== 'string' || /[\u0000-\u0009\u000b-\u001f\u007f]/.test(value))
    return false;
  const seen = new Map();
  for (const line of value.split('\n')) {
    const equals = line.indexOf('=');
    if (equals <= 0)
      return false;
    const key = line.slice(0, equals);
    if (!['renderer', 'vendor', 'int_params'].includes(key) || seen.has(key))
      return false;
    seen.set(key, line.slice(equals + 1));
  }
  if (seen.size !== 3 || !seen.get('renderer').trim() || !seen.get('vendor').trim())
    return false;
  const entries = seen.get('int_params').split(',');
  return entries.every(entry => /^\d+\|-?\d+$/.test(entry));
}

function readUserValue(prefs, name, type) {
  if (!prefs.prefHasUserValue(name))
    return undefined;
  if (type === 'int')
    return prefs.getIntPref(name);
  if (type === 'bool')
    return prefs.getBoolPref(name);
  return prefs.getStringPref(name);
}

function writeUserValue(prefs, name, type, value) {
  if (type === 'int')
    prefs.setIntPref(name, value);
  else if (type === 'bool')
    prefs.setBoolPref(name, value);
  else
    prefs.setStringPref(name, value);
}

// The value as the pref holds it, or an error naming the pref. `ianaZone` spells a zone as ICU does.
function checked(name, spec, value, ianaZone) {
  const wrong = what => refuse(`'${name}' ${what}; nothing was written`);
  if (spec.type === 'int') {
    if (typeof value !== 'number' || !Number.isInteger(value))
      throw wrong('must be an integer');
    if (value < spec.min || value > spec.max)
      throw wrong(`must be between ${spec.min} and ${spec.max}`);
    return value;
  }
  if (spec.type === 'bool') {
    if (typeof value !== 'boolean')
      throw wrong('must be a boolean');
    return value;
  }
  if (typeof value !== 'string')
    throw wrong('must be a string');
  if (spec.domain === 'zone') {
    // The zone is written as ICU spells it, as BrowserContext.setTimezoneOverride stores it: Intl accepts any case and
    // ICU's own lookup, the one the engine's realms go through, is exact.
    const zone = isText(value) ? ianaZone(value) : undefined;
    if (zone === undefined)
      throw wrong('must be a time zone the engine opens');
    return zone;
  }
  if (spec.domain === 'webgl') {
    if (!isWebglPersona(value))
      throw wrong('must be three lines renderer=<text>, vendor=<text> and int_params=ENUM|value,ENUM|value, each once');
    return value;
  }
  if (spec.domain === 'voices') {
    if (!isVoices(value))
      throw wrong('must be a list of NAME|LANG|D|L entries separated by commas, D being 0 and L being 1, as every voice of SAPI is');
    return value;
  }
  if (!isText(value))
    throw wrong('must be a non-empty list of languages');
  return value;
}

// Every check, and nothing written. Returns what to write.
function plan({ registry, ianaZone, prefs: prefService, table }, { contexts, prefs }) {
  if (!Array.isArray(contexts))
    throw refuse('contexts must be a list');
  if (prefs === null || typeof prefs !== 'object' || Array.isArray(prefs))
    throw refuse('prefs must be an object of name and value');

  const specs = new Map(table);
  for (const name of Object.keys(prefs)) {
    if (!specs.has(name))
      throw refuse(`'${name}' is not one of the values that change while the browser runs; nothing was written`);
  }
  const writes = [];
  for (const [name, spec] of table) {
    if (!Object.prototype.hasOwnProperty.call(prefs, name))
      continue;
    writes.push([name, spec.type, checked(name, spec, prefs[name], ianaZone)]);
  }

  const seen = new Set();
  const fields = [];
  for (const entry of contexts) {
    if (entry === null || typeof entry !== 'object')
      throw refuse('every context must be an object');
    for (const key of Object.keys(entry)) {
      if (!['browserContextId', 'timezoneId', 'locale'].includes(key))
        throw refuse(`a context has no '${key}'; nothing was written`);
    }
    const { browserContextId, timezoneId, locale } = entry;
    if (seen.has(browserContextId))
      throw refuse(`the context ${browserContextId} is named twice; nothing was written`);
    seen.add(browserContextId);
    const context = registry.browserContextForId(browserContextId);
    if (!context)
      throw refuse(`no browser context ${browserContextId}; nothing was written`);
    if (timezoneId !== undefined && (!isText(timezoneId) || ianaZone(timezoneId) === undefined))
      throw refuse(`'${timezoneId}' is not a time zone the engine opens; nothing was written`);
    if (locale !== undefined && !isText(locale))
      throw refuse(`the locale of a context must be a non-empty list of languages; nothing was written`);
    fields.push({
      context,
      timezoneId: timezoneId === undefined ? undefined : ianaZone(timezoneId),
      locale,
      was: { timezoneOverride: context.timezoneOverride, languageOverride: context.languageOverride },
    });
  }
  return { fields, writes, was: writes.map(([name, type]) => [name, type, readUserValue(prefService, name, type)]) };
}

// Best effort: the error that matters is the one that started the roll back.
function rollBack(prefService, written, fields) {
  for (const [name, type, value] of [...written].reverse()) {
    try {
      if (value === undefined) {
        if (prefService.prefHasUserValue(name))
          prefService.clearUserPref(name);
      } else if (readUserValue(prefService, name, type) !== value) {
        writeUserValue(prefService, name, type, value);
      }
    } catch (e) {}
  }
  for (const { context, was, timezoneId, locale } of fields) {
    try {
      // A context that had no value of its own goes back to the session's, which the prefs above already are.
      if (locale !== undefined)
        context.setLanguageOverride(was.languageOverride);
      if (timezoneId !== undefined)
        context.setTimezoneOverride(was.timezoneOverride);
    } catch (e) {}
  }
}

/**
 * `deps`: `registry` (the TargetRegistry), `ianaZone` (TargetRegistry.js), `prefs` (Services.prefs) and, for a test,
 * `table` (default LIVE_PREFS).
 * Throws, with nothing changed, when the message is refused; throws after putting everything back when a write fails.
 */
export function applyPersonaLive(deps, params) {
  deps = { table: LIVE_PREFS, ...deps };
  const { fields, writes, was } = plan(deps, params);
  const prefService = deps.prefs;
  const written = [];
  const touched = [];
  try {
    // The prefs first, then the fields: the event of a changed language is raised by the field of the context
    // (BrowsingContext::DidSet(LanguageOverride)), and its handler already finds the new header and the new floors.
    for (const [name, type, value] of writes) {
      if (readUserValue(prefService, name, type) === value)
        continue;
      written.push(was.find(([known]) => known === name));
      writeUserValue(prefService, name, type, value);
    }
    for (const field of fields) {
      touched.push(field);
      if (field.timezoneId !== undefined)
        field.context.setTimezoneOverride(field.timezoneId);
      if (field.locale !== undefined)
        field.context.setLanguageOverride(field.locale);
    }
  } catch (e) {
    rollBack(prefService, written, touched);
    throw e;
  }
}
