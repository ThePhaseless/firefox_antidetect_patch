// Browser.applyPersonaLive: the values of the persona that change while the browser runs (the time zone, the languages, the
// processors, the seed of the canvas noise, the time of the media devices, the quota, reduced motion and transparency, the
// voices, the GPU a page reads) arrive in ONE task, from a CLOSED TABLE of name, type and domain, all or nothing.
//
// The core changes the persona file of a running browser and sends this message; nothing else may change a pref at run time.
// Every `zoom.stealth.*` pref is `mirror: always`, so a constant of the persona written live would be read by a page at once:
// a name out of the table, a value of another type or a value out of its domain is refused and NOTHING is written. The real
// TargetRegistry and BrowserContext (their setters of the time zone and of the language), the real PersonaLive.js and the real
// BrowserHandler.js run here on stubs.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const exists = rel => fs.existsSync(path.join(ROOT, rel));
const read = rel => fs.readFileSync(path.join(ROOT, rel), 'utf8');

// A name the file does not define is undefined, so a test that needs it fails on its own assertion, not on a ReferenceError.
function load(file, scope, names) {
  const source = read(file).replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.map(n => `${n}: typeof ${n} === 'undefined' ? undefined : ${n}`).join(', ')} };`, scope);
  return scope.__names;
}

const Cr = { NS_BINDING_ABORTED: 0x804b0002, NS_ERROR_FAILURE: 0x80004005 };
const Ci = { nsIProtocolProxyChannelFilter: {} };

class EventEmitter {
  on() {}
  off() {}
  once() {}
  emit() {}
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Services: { obs: { addObserver() {}, removeObserver() {} } },
  Ci, Cr,
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

// The user values of a pref branch, and the order of the writes (`fail` names a pref whose write throws).
function fakePrefs(initial = {}) {
  const user = new Map(Object.entries(initial));
  const defaults = new Map();
  const log = [];
  const state = { fail: null };
  const need = name => {
    if (!user.has(name))
      throw new Error('NS_ERROR_UNEXPECTED ' + name);
    return user.get(name);
  };
  const write = (name, v) => {
    if (state.fail === name)
      throw new Error('NS_ERROR_FAILURE ' + name);
    log.push(['set', name, v]);
    user.set(name, v);
  };
  return {
    user, defaults, log, state,
    prefHasUserValue: name => user.has(name),
    getIntPref: need, getBoolPref: need,
    // Like Services.prefs: the fallback answers when nothing has a value.
    getStringPref: (name, fallback) => user.has(name) || fallback === undefined ? need(name) : fallback,
    setIntPref: write, setBoolPref: write, setStringPref: write,
    clearUserPref: name => { log.push(['clear', name]); user.delete(name); },
    // writeContainerTimezones and writeContainerLanguages (TargetRegistry.js) write the zones and the languages of the
    // contexts as a default value.
    getDefaultBranch: () => ({ setStringPref: (name, v) => { defaults.set(name, v); } }),
  };
}

const GPU_A = 'renderer=ANGLE (NVIDIA, NVIDIA GeForce GTX 1660 Direct3D11 vs_5_0 ps_5_0, D3D11)\nvendor=Google Inc. (NVIDIA)\nint_params=3379|16384,35658|4095';
const GPU_B = 'renderer=ANGLE (AMD, AMD Radeon RX 6600 Direct3D11 vs_5_0 ps_5_0, D3D11)\nvendor=Google Inc. (AMD)\nint_params=3379|16384,35658|16383';

const START = {
  'juggler.timezone.override': 'Europe/Rome',
  'juggler.locale.override': 'it-IT, it, en-US, en',
  'intl.locale.requested': 'it-IT',
  'intl.accept_languages': 'it-IT, it, en-US, en',
  'zoom.stealth.hw_concurrency': 8,
  'zoom.stealth.fpp.hw_seed': 1234,
  'zoom.stealth.media.enumeration_ms': 120,
  'zoom.stealth.storage.disk_capacity_kib': 41943040,
  'ui.prefersReducedMotion': 0,
  'ui.prefersReducedTransparency': 0,
  'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT|0|1,Microsoft David|en-US|0|1',
  'zoom.stealth.webgl.persona': GPU_A,
};

const NEW = {
  'juggler.timezone.override': 'Asia/Tokyo',
  'juggler.locale.override': 'ja-JP, ja, en-US, en',
  'intl.locale.requested': 'ja-JP',
  'intl.accept_languages': 'ja-JP, ja, en-US, en',
  'zoom.stealth.hw_concurrency': 12,
  'zoom.stealth.fpp.hw_seed': 777,
  'zoom.stealth.media.enumeration_ms': 300,
  'zoom.stealth.storage.disk_capacity_kib': 83886080,
  'ui.prefersReducedMotion': 1,
  'ui.prefersReducedTransparency': 1,
  'zoom.stealth.voices.list': 'Microsoft Haruka|ja-JP|0|1',
  'zoom.stealth.webgl.persona': GPU_B,
};

// What the session holds: the registry with two contexts, the prefs, and the handler that receives the message. The context
// setters are the product's, so the order of the effects (a field of a context, a pref) is the one the clock keeps.
function session(initial = START, table) {
  const prefs = fakePrefs(initial);
  const clock = [];
  for (const fn of ['setStringPref', 'setIntPref', 'setBoolPref']) {
    const base = prefs[fn];
    prefs[fn] = (name, v) => { base(name, v); clock.push(`pref:${name}`); };
  }
  const { TargetRegistry, BrowserContext, ianaZone } = load('TargetRegistry.js', {
    Ci, Cc: {}, Components: { results: Cr },
    ChromeUtils: { importESModule: () => ({ Helper, GoneContexts: class {}, ContextualIdentityService: {
      create: () => ({ userContextId: 10 + registry._browserContextIdToBrowserContext.size }),
      remove() {}, getPublicIdentities: () => [],
    } }), getAllDOMProcesses: () => [] },
    Services: { prefs, obs: { notifyObservers() {} } },
    NetUtil: {}, dump: () => {}, setTimeout, Date, Intl,
  }, ['TargetRegistry', 'BrowserContext', 'ianaZone']);
  const registry = Object.create(TargetRegistry.prototype);
  registry._browserContextIdToBrowserContext = new Map();
  registry._userContextIdToBrowserContext = new Map();
  const fieldLog = [];
  const newContext = id => {
    const context = new BrowserContext(registry, id, false);
    // The pages of the context are what the setters update: one fake page per context, and the log of what it was told.
    context.pages = new Set([{
      updateLanguageOverride: () => { fieldLog.push(['language', id, context.languageOverride]); clock.push('field:language'); },
      updateTimezoneOverride: () => { fieldLog.push(['timezone', id, context.timezoneOverride]); clock.push('field:timezone'); },
    }]);
    return context;
  };
  const first = newContext('ctx-1');
  const second = newContext('ctx-2');

  const personaLive = exists('PersonaLive.js')
    ? load('PersonaLive.js', {}, ['applyPersonaLive', 'LIVE_PREFS'])
    : { applyPersonaLive: undefined, LIVE_PREFS: undefined };
  const modules = {
    TargetRegistry, ianaZone, applyPersonaLive: personaLive.applyPersonaLive, Helper,
    AddonManager: {}, XPIProvider: {}, PageHandler: class {}, AppConstants: {},
    stealthBeforeFirstWindow() {}, stealthAfterWindow() {},
  };
  const { BrowserHandler } = load('protocol/BrowserHandler.js', {
    ChromeUtils: { importESModule: () => modules }, Services: { prefs }, dump: () => {},
  }, ['BrowserHandler']);
  const handler = Object.create(BrowserHandler.prototype);
  handler._targetRegistry = registry;
  // A test table goes straight to the module's function, as the handler would call it.
  const send = table
    ? async params => personaLive.applyPersonaLive({ registry, ianaZone, prefs, table }, params)
    : params => handler['Browser.applyPersonaLive'](params);
  return { prefs, fieldLog, clock, first, second, send, handler, LIVE_PREFS: personaLive.LIVE_PREFS };
}

const asEntries = obj => Object.entries(obj);

test('the message exists in the protocol and in the handler, and a page has no way to reach it', () => {
  assert.match(read('protocol/Protocol.js'), /'applyPersonaLive': \{/, 'declared in the protocol');
  const { handler } = session();
  assert.equal(typeof handler['Browser.applyPersonaLive'], 'function', 'the handler has the message');
  // The message lives in the parent's files: no file a page's process loads names it.
  for (const file of fs.readdirSync(path.join(ROOT, 'content'))) {
    if (file.endsWith('.js') || file.endsWith('.mjs') || file.endsWith('.jsm'))
      assert.doesNotMatch(read(path.join('content', file)), /applyPersonaLive|PersonaLive|persona-voices/, file);
  }
  assert.match(read('moz.build'), /"PersonaLive\.js"/, 'the module is shipped');
});

test('the time zone, the languages of the contexts and the twelve prefs change in one call, each with its own type', async () => {
  const { prefs, first, second, send } = session();
  await send({
    contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Asia/Tokyo', locale: NEW['intl.accept_languages'] }, { browserContextId: 'ctx-2', timezoneId: 'America/Phoenix' }],
    prefs: NEW,
  });
  assert.equal(first.timezoneOverride, 'Asia/Tokyo');
  assert.equal(first.languageOverride, 'ja-JP, ja, en-US, en');
  assert.equal(second.timezoneOverride, 'America/Phoenix');
  assert.equal(second.languageOverride, undefined, 'a context that asked for no language keeps its own state');
  for (const [name, value] of Object.entries(NEW))
    assert.equal(prefs.user.get(name), value, name);
});

test('the language of a context is written as the pref the service workers follow, a default value, one entry per context that asked', async () => {
  const { prefs, send } = session();
  assert.equal(prefs.defaults.get('stealthfox.language.containers'), undefined, 'nothing before a language is asked');
  // The service workers live in a process that holds no BrowsingContext of their container: the field never reaches them,
  // a pref does (dom/workers/StealthContainerTimezone.cpp follows it). The userContextIds of the two contexts are 10 and 11.
  await send({ contexts: [{ browserContextId: 'ctx-1', locale: 'ja-JP, ja;q=0.9' }, { browserContextId: 'ctx-2', timezoneId: 'America/Phoenix' }], prefs: {} });
  assert.equal(prefs.defaults.get('stealthfox.language.containers'), '10=ja-JP, ja;q=0.9', 'a context that asked for no language has no entry');
  await send({ contexts: [{ browserContextId: 'ctx-2', locale: 'de-DE, de' }], prefs: {} });
  assert.equal(prefs.defaults.get('stealthfox.language.containers'), '10=ja-JP, ja;q=0.9|11=de-DE, de', 'entries by id, separated by |');
  assert.equal(prefs.user.has('stealthfox.language.containers'), false, 'a default value: a profile never saves it');
});

test('the prefs come first, in the order of the table, then the fields of the contexts', async () => {
  const { clock, send } = session();
  await send({ contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Asia/Tokyo', locale: NEW['intl.accept_languages'] }], prefs: NEW });
  assert.deepEqual(clock, [
    'pref:juggler.timezone.override', 'pref:juggler.locale.override', 'pref:intl.locale.requested', 'pref:intl.accept_languages',
    'pref:zoom.stealth.hw_concurrency', 'pref:zoom.stealth.fpp.hw_seed', 'pref:zoom.stealth.media.enumeration_ms',
    'pref:zoom.stealth.storage.disk_capacity_kib', 'pref:ui.prefersReducedMotion', 'pref:ui.prefersReducedTransparency',
    'pref:zoom.stealth.voices.list', 'pref:zoom.stealth.webgl.persona',
    'field:timezone', 'field:language',
  ]);
});

test('the table is exactly the twelve names of the list of live values, with their types', () => {
  const { LIVE_PREFS } = session();
  assert.deepEqual(Array.from(LIVE_PREFS || [], ([name, spec]) => `${name}:${spec.type}`), [
    'juggler.timezone.override:string', 'juggler.locale.override:string', 'intl.locale.requested:string', 'intl.accept_languages:string',
    'zoom.stealth.hw_concurrency:int', 'zoom.stealth.fpp.hw_seed:int', 'zoom.stealth.media.enumeration_ms:int',
    'zoom.stealth.storage.disk_capacity_kib:int', 'ui.prefersReducedMotion:int', 'ui.prefersReducedTransparency:int',
    'zoom.stealth.voices.list:string', 'zoom.stealth.webgl.persona:string',
  ]);
});

test('every other zoom.stealth.* pref of the engine, and the other values that stay fixed, are refused and nothing is written', async () => {
  const yaml = fs.readFileSync(path.join(ROOT, '..', 'modules', 'libpref', 'init', 'StealthPrefList.yaml'), 'utf8');
  const stealth = [...yaml.matchAll(/^- name: (zoom\.stealth\.[\w.]+)$/gm)].map(m => m[1]);
  assert.ok(stealth.length > 40, 'the engine declares its prefs in that file: ' + stealth.length);
  const { LIVE_PREFS } = session();
  const live = new Set(Array.from(LIVE_PREFS || [], ([name]) => name));
  assert.equal(live.size, 12, 'the table that decides what is fixed is the real one');
  const fixed = stealth.filter(name => !live.has(name));
  // The ones the decision names, besides the whole yaml: the screen, the scale, the text, the codecs, the GPU.
  const named = ['zoom.stealth.screen.width', 'zoom.stealth.screen.height',
    'zoom.stealth.fonts.manifest', 'zoom.stealth.webgl.extensions', 'zoom.stealth.webgl.float_params'];
  for (const name of named)
    assert.ok(stealth.includes(name), `the yaml declares ${name}`);
  // The three prefs the composite replaces are gone from the engine and are no name of the table.
  const others = ['zoom.stealth.webgl.renderer', 'zoom.stealth.webgl.vendor', 'zoom.stealth.webgl.int_params',
    'ui.invertedColors', 'ui.useAccessibilityTheme', 'ui.systemUsesDarkTheme', 'ui.textScaleFactor', 'ui.useOverlayScrollbars', 'ui.systemScrollbarSize',
    'ui.font.menu', 'ui.font.menu.size', 'widget.non-native-theme.scrollbar.style', 'font.size.monospace.x-western', 'layout.css.devPixelsPerPx',
    'network.proxy.type', 'stealthfox.timezone.containers', 'stealthfox.language.containers', 'general.useragent.override', 'media.av1.enabled', 'layout.frame_rate'];
  const { prefs, first, fieldLog, clock, send } = session();
  for (const name of [...new Set([...fixed, ...others])]) {
    await assert.rejects(send({
      contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Asia/Tokyo' }],
      prefs: { 'intl.accept_languages': NEW['intl.accept_languages'], [name]: 1920 },
    }), error => {
      assert.match(error.message, /^Browser\.applyPersonaLive: /);
      assert.ok(error.message.includes(`'${name}'`), error.message);
      return true;
    }, name);
  }
  assert.deepEqual(prefs.log, [], 'no write');
  assert.deepEqual([...prefs.user], asEntries(START), 'the prefs are as they were');
  assert.equal(first.timezoneOverride, undefined, 'the zone of the context is as it was');
  assert.deepEqual(fieldLog, [], 'no page was told anything');
  assert.deepEqual(clock, []);
});

test('a value of another type or out of its domain is refused before anything is written', async () => {
  const cases = [
    ['hw_concurrency 0', { 'zoom.stealth.hw_concurrency': 0 }],
    ['hw_concurrency 1025', { 'zoom.stealth.hw_concurrency': 1025 }],
    ['hw_concurrency 4.5', { 'zoom.stealth.hw_concurrency': 4.5 }],
    ['hw_concurrency as a string', { 'zoom.stealth.hw_concurrency': '8' }],
    ['hw_concurrency as a boolean', { 'zoom.stealth.hw_concurrency': true }],
    ['hw_seed 0 would switch the engine off', { 'zoom.stealth.fpp.hw_seed': 0 }],
    ['hw_seed negative', { 'zoom.stealth.fpp.hw_seed': -5 }],
    ['hw_seed over an int32', { 'zoom.stealth.fpp.hw_seed': 2147483648 }],
    ['hw_seed NaN', { 'zoom.stealth.fpp.hw_seed': NaN }],
    ['enumeration_ms negative', { 'zoom.stealth.media.enumeration_ms': -1 }],
    ['enumeration_ms over ten minutes', { 'zoom.stealth.media.enumeration_ms': 600001 }],
    ['disk under 10 MiB', { 'zoom.stealth.storage.disk_capacity_kib': 10239 }],
    ['disk over int32', { 'zoom.stealth.storage.disk_capacity_kib': 2147483648 }],
    ['reduced motion 2', { 'ui.prefersReducedMotion': 2 }],
    ['reduced transparency as a boolean', { 'ui.prefersReducedTransparency': true }],
    ['a language as a number', { 'intl.accept_languages': 7 }],
    ['an empty language does not clear a pref', { 'intl.accept_languages': '' }],
    ['a zone the engine does not open (pref)', { 'juggler.timezone.override': 'Mars/Olympus' }],
    ['voices as an array', { 'zoom.stealth.voices.list': ['Microsoft Elsa|it-IT|0|1'] }],
    ['voices empty', { 'zoom.stealth.voices.list': '' }],
    ['voices with an entry that has no flags', { 'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT' }],
    ['voices with a flag that is not 0 or 1', { 'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT|2|1' }],
    // No retail Windows has them: SAPI adds every voice with localService true and none as the default (SapiService.cpp:315-316).
    ['voices with a default voice', { 'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT|1|1' }],
    ['voices with a voice that is not local', { 'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT|0|0' }],
    ['voices with one good entry and one default voice', { 'zoom.stealth.voices.list': 'Microsoft Elsa|it-IT|0|1,Microsoft David|en-US|1|1' }],
    ['a GPU as an object', { 'zoom.stealth.webgl.persona': { renderer: 'x' } }],
    ['a GPU without int_params', { 'zoom.stealth.webgl.persona': 'renderer=ANGLE\nvendor=Google Inc.' }],
    ['a GPU without vendor', { 'zoom.stealth.webgl.persona': 'renderer=ANGLE\nint_params=3379|16384' }],
    ['a GPU with an empty renderer', { 'zoom.stealth.webgl.persona': 'renderer=\nvendor=Google Inc.\nint_params=3379|16384' }],
    ['a GPU with a key twice', { 'zoom.stealth.webgl.persona': 'renderer=A\nrenderer=B\nvendor=V\nint_params=3379|16384' }],
    ['a GPU with a key that is not one', { 'zoom.stealth.webgl.persona': 'renderer=A\nvendor=V\nint_params=3379|16384\nfloat_params=1|2' }],
    ['a GPU with an int_params entry that has no value', { 'zoom.stealth.webgl.persona': 'renderer=A\nvendor=V\nint_params=3379|16384,35658' }],
    ['a GPU with an int_params value that is no integer', { 'zoom.stealth.webgl.persona': 'renderer=A\nvendor=V\nint_params=3379|big' }],
    ['a GPU with an empty int_params', { 'zoom.stealth.webgl.persona': 'renderer=A\nvendor=V\nint_params=' }],
    ['a GPU with a line that has no key', { 'zoom.stealth.webgl.persona': 'renderer=A\nvendor=V\n=3379|1\nint_params=3379|16384' }],
    ['a GPU with a control character', { 'zoom.stealth.webgl.persona': 'renderer=A\u0001\nvendor=V\nint_params=3379|16384' }],
    ['one wrong value among right ones', { 'intl.accept_languages': 'de-DE, de', 'zoom.stealth.hw_concurrency': 0 }],
    ['prefs that is not an object', ['intl.accept_languages']],
  ];
  for (const [what, prefsParam] of cases) {
    const { prefs, first, fieldLog, clock, send } = session();
    await assert.rejects(send({ contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Asia/Tokyo' }], prefs: prefsParam }), /^Error: Browser\.applyPersonaLive: /, what);
    assert.deepEqual(prefs.log, [], `${what}: no write`);
    assert.equal(first.timezoneOverride, undefined, `${what}: no field`);
    assert.deepEqual([fieldLog, clock], [[], []], `${what}: nothing was told`);
  }
  // The control: every name of the table, with a right value, is accepted on its own.
  for (const [name, value] of Object.entries(NEW)) {
    const { prefs, send } = session();
    await send({ contexts: [], prefs: { [name]: value } });
    assert.equal(prefs.user.get(name), value, name);
  }
});

test('what a context cannot hold is refused before anything is written', async () => {
  const cases = [
    ['a zone the engine does not open', { contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Mars/Olympus' }], prefs: { 'intl.accept_languages': 'de-DE, de' } }],
    ['an offset is not a zone ICU opens', { contexts: [{ browserContextId: 'ctx-1', timezoneId: '+05:00' }], prefs: {} }],
    ['a context that does not exist', { contexts: [{ browserContextId: 'ctx-9', locale: 'de-DE, de' }], prefs: { 'intl.accept_languages': 'de-DE, de' } }],
    ['a context named twice', { contexts: [{ browserContextId: 'ctx-1', locale: 'de-DE, de' }, { browserContextId: 'ctx-1', locale: 'fr-FR, fr' }], prefs: {} }],
    ['an empty locale of a context', { contexts: [{ browserContextId: 'ctx-1', locale: '' }], prefs: {} }],
    ['a key a context does not have', { contexts: [{ browserContextId: 'ctx-1', geolocation: {} }], prefs: {} }],
  ];
  for (const [what, params] of cases) {
    const { prefs, first, send, fieldLog } = session();
    await assert.rejects(send(params), /^Error: Browser\.applyPersonaLive: /, what);
    assert.deepEqual(prefs.log, [], `${what}: no write`);
    assert.equal(first.timezoneOverride, undefined, `${what}: no field`);
    assert.equal(first.languageOverride, undefined, `${what}: no field`);
    assert.deepEqual(fieldLog, [], `${what}: no page was told`);
  }
});

test('the zone is written as ICU spells it, which is what the field of a context holds', async () => {
  const { prefs, first, send } = session();
  await send({ contexts: [{ browserContextId: 'ctx-1', timezoneId: 'america/phoenix' }], prefs: { 'juggler.timezone.override': 'asia/tokyo' } });
  assert.equal(prefs.user.get('juggler.timezone.override'), 'Asia/Tokyo');
  assert.equal(first.timezoneOverride, 'America/Phoenix');
});

test('a pref that already holds the value is not written again: the pref observers of the engine hear only a change', async () => {
  const { prefs, send } = session();
  await send({ contexts: [], prefs: { ...START, 'intl.locale.requested': 'ja-JP' } });
  assert.deepEqual(prefs.log, [['set', 'intl.locale.requested', 'ja-JP']]);
});

test('the voices are one pref written once: the engine says `voiceschanged` from the pref in each content process, so no message of ours carries it', async () => {
  const { prefs, send } = session();
  await send({ contexts: [], prefs: { 'zoom.stealth.voices.list': NEW['zoom.stealth.voices.list'] } });
  assert.deepEqual(prefs.log, [['set', 'zoom.stealth.voices.list', NEW['zoom.stealth.voices.list']]]);
  assert.doesNotMatch(read('PersonaLive.js'), /notifyObservers/, 'no notice crosses a process from this file');
});

test('the GPU is ONE pref: one write, and a page that reads the three values reads them from one value', async () => {
  const { prefs, send } = session();
  await send({ contexts: [], prefs: { 'zoom.stealth.webgl.persona': GPU_B } });
  assert.deepEqual(prefs.log, [['set', 'zoom.stealth.webgl.persona', GPU_B]], 'one write carries renderer, vendor and int_params');
});

test('a write that fails puts the prefs back in the opposite order, ints and strings, and then the fields of the contexts', async () => {
  const { prefs, first, second, send, fieldLog } = session();
  // The context had a language and a zone of its own before the message.
  first.setLanguageOverride('de-DE, de, en-US, en');
  first.setTimezoneOverride('Europe/Berlin');
  fieldLog.length = 0;
  prefs.state.fail = 'zoom.stealth.webgl.persona';
  await assert.rejects(send({
    contexts: [{ browserContextId: 'ctx-1', timezoneId: 'Asia/Tokyo', locale: NEW['intl.accept_languages'] }, { browserContextId: 'ctx-2', timezoneId: 'America/Phoenix' }],
    prefs: NEW,
  }), /NS_ERROR_FAILURE zoom\.stealth\.webgl\.persona/);
  prefs.state.fail = null;
  assert.deepEqual([...prefs.user], asEntries(START), 'the twelve prefs are the user values they were, with their types');
  assert.equal(first.languageOverride, 'de-DE, de, en-US, en');
  assert.equal(first.timezoneOverride, 'Europe/Berlin');
  assert.deepEqual(fieldLog, [], 'the fields were never touched: the failure came before them');
  assert.notEqual(second.timezoneOverride, 'America/Phoenix');
  const sets = prefs.log.filter(entry => entry[0] === 'set').map(entry => entry[1]);
  assert.equal(sets.length, 22, 'eleven written, eleven put back');
  assert.deepEqual(sets.slice(11), sets.slice(0, 11).reverse(), 'rolled back in the opposite order');
});

test('a field that fails after the prefs puts the prefs and the fields back', async () => {
  const { prefs, first, second, send } = session();
  second.setTimezoneOverride = () => { throw new Error('NS_ERROR_FAILURE field'); };
  first.setLanguageOverride('de-DE, de');
  await assert.rejects(send({
    contexts: [{ browserContextId: 'ctx-1', locale: NEW['intl.accept_languages'] }, { browserContextId: 'ctx-2', timezoneId: 'America/Phoenix' }],
    prefs: NEW,
  }), /NS_ERROR_FAILURE field/);
  assert.deepEqual([...prefs.user], asEntries(START));
  assert.equal(first.languageOverride, 'de-DE, de');
});

test('a pref that had no user value goes back to having none', async () => {
  const { prefs, send } = session({ 'juggler.timezone.override': 'Europe/Rome' });
  prefs.state.fail = 'zoom.stealth.fpp.hw_seed';
  await assert.rejects(send({ contexts: [], prefs: { ...NEW } }), /NS_ERROR_FAILURE/);
  assert.deepEqual([...prefs.user], [['juggler.timezone.override', 'Europe/Rome']]);
});

test('a boolean pref is checked and written as a boolean, and put back as one', async () => {
  const table = [['test.flag', { type: 'bool' }]];
  const { prefs, send } = session({ 'test.flag': false }, table);
  await assert.rejects(send({ contexts: [], prefs: { 'test.flag': 1 } }), /'test\.flag' must be a boolean/);
  await send({ contexts: [], prefs: { 'test.flag': true } });
  assert.equal(prefs.user.get('test.flag'), true);
  prefs.state.fail = 'test.flag';
  await assert.rejects(send({ contexts: [], prefs: { 'test.flag': false } }), /NS_ERROR_FAILURE/);
  assert.equal(prefs.user.get('test.flag'), true);
});
