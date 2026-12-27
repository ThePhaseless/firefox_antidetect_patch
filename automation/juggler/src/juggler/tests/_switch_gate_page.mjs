// The page of the tests of the change of process: the real PageHandler and the real SwitchGate on a <browser> whose
// method the engine calls as CanonicalBrowsingContext::ChangeRemoteness does (XPCOM proxy of the element).

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function load(file, scope, names) {
  const source = fs.readFileSync(path.join(ROOT, file), 'utf8').replace(/^export /gm, '');
  vm.createContext(scope);
  vm.runInContext(source + `\n;globalThis.__names = { ${names.join(', ')} };`, scope);
  return scope.__names;
}

class EventEmitter {
  constructor() { this.listeners = new Map(); }
  on(name, listener) { this.listeners.set(name, [...(this.listeners.get(name) || []), listener]); }
  off(name, listener) { this.listeners.set(name, (this.listeners.get(name) || []).filter(l => l !== listener)); }
  once() {}
  emit(name, ...args) { for (const listener of [...(this.listeners.get(name) || [])]) listener(name, ...args); }
}

function observers() {
  const byTopic = new Map();
  return {
    addObserver: (handler, topic) => byTopic.set(topic, [...(byTopic.get(topic) || []), handler]),
    removeObserver: (handler, topic) => byTopic.set(topic, (byTopic.get(topic) || []).filter(h => h !== handler)),
    notify: (subject, topic, data) => { for (const handler of byTopic.get(topic) || []) handler(subject, topic, data); },
  };
}

const Events = (...names) => Object.fromEntries(names.map(name => [name, Symbol(name)]));
const anything = () => new Proxy({}, { get: () => class {} });

function modulesOn(obs) {
  const modules = {
    'resource://gre/modules/EventEmitter.sys.mjs': { EventEmitter },
    'resource://gre/modules/NetUtil.sys.mjs': { NetUtil: { newURI: spec => ({ spec, hasRef: false }) } },
  };
  const Services = { obs, io: { newURI: spec => ({ spec }) }, scriptSecurityManager: { getSystemPrincipal: () => ({}) } };
  const { Helper } = load('Helper.js', {
    Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
    Ci: {},
    Services,
    ChromeUtils: { importESModule: url => modules[url] || {} },
  }, ['Helper']);
  modules['resource://gre/modules/juggler/Helper.js'] = { Helper, EventWatcher: class {} };
  for (const name of ['FrameLifecycle', 'FrameNavigations']) {
    modules[`resource://gre/modules/juggler/${name}.js`] =
        load(`${name}.js`, { ChromeUtils: { importESModule: url => modules[url] } }, [name]);
  }
  return { modules, Services, Helper };
}

function theSwitchGate() {
  const { SwitchGate } = load('TargetRegistry.js', {
    ChromeUtils: { importESModule: anything, generateQI: () => () => {} },
    Ci: {}, Cc: {}, Components: { interfaces: {}, classes: {}, results: {}, utils: {} }, Services: {},
  }, ['SwitchGate: typeof SwitchGate === "function" ? SwitchGate : undefined']);
  return SwitchGate;
}

// The <browser>: an element with the method of its class on the prototype, and its events.
class FakeBrowser {
  constructor() { this.listeners = new Map(); this.calls = []; }
  prepareToChangeRemoteness() { this.calls.push(this); return Promise.resolve('flushed'); }
  addEventListener(type, listener) { this.listeners.set(type, [...(this.listeners.get(type) || []), listener]); }
  removeEventListener(type, listener) { this.listeners.set(type, (this.listeners.get(type) || []).filter(l => l !== listener)); }
  dispatch(type) { for (const listener of [...(this.listeners.get(type) || [])]) listener({ type }); }
}

export function makePage() {
  const obs = observers();
  const { modules, Services, Helper } = modulesOn(obs);
  const helper = new Helper();
  const network = {};
  helper.decorateAsEventEmitter(network);
  network.onMainFrameNavigationCommitted = () => {};
  modules['resource://gre/modules/juggler/NetworkObserver.js'] = {
    NetworkObserver: class {},
    PageNetwork: { forPageTarget: () => network, Events: Events('Request', 'Response', 'RequestFinished', 'RequestFailed') },
  };
  modules['resource://gre/modules/juggler/TargetRegistry.js'] = {
    PageTarget: { Events: Events('DialogOpened', 'ContentDetached', 'Crashed', 'ScreencastFrame') },
  };
  const { PageHandler } = load('protocol/PageHandler.js', {
    Components: { classes: {}, interfaces: { nsIWebNavigation: {}, nsIReferrerInfo: {} }, utils: {}, results: {}, Constructor: () => class {} },
    Services,
    ChromeUtils: { importESModule: url => modules[url] || anything() },
    dump: () => {},
  }, ['PageHandler']);

  const loads = [];
  let nextId = 100;
  const context = (parent = null) => {
    const bc = {
      id: nextId++, parent, browserId: 9, isContent: true, webProgress: {}, currentRemoteType: 'web', children: [],
      embedderElement: { canGoBackIgnoringUserInteraction: true, canGoForward: true },
      loadURI: uri => loads.push(['loadURI', bc.id, uri.spec]),
      goBack: () => loads.push(['goBack', bc.id]),
      goForward: () => loads.push(['goForward', bc.id]),
      stop: () => {},
      getAllBrowsingContextsInSubtree: () => [bc],
    };
    if (parent) parent.children.push(bc);
    return bc;
  };

  const browser = new FakeBrowser();
  const tasks = [];
  const SwitchGate = theSwitchGate();
  const page = { loads, browser, top: context(), obs, context };
  const target = {
    linkedBrowser: () => ({ browsingContext: page.top }),
    frameIdToBrowsingContext: frameId => frameId === 'mainframe-9' ? page.top : page.top.children[0],
    switchGate: SwitchGate && new SwitchGate(browser, callback => tasks.push(callback)),
    activateAndRun: async callback => callback(),
    _tab: { linkedBrowser: { ownerDocument: { getElementById: () => ({ doCommand: () => loads.push(['reload']) }) } } },
  };
  helper.decorateAsEventEmitter(target);
  const events = [];
  const channel = { connect: () => ({ send() {}, emit() {}, dispose() {} }), register: () => () => {} };
  page.handler = new PageHandler(target, { emitEvent: (name, payload) => events.push([name, payload]) }, channel);
  page.target = target;
  page.events = events;
  page.runTasks = () => { for (const task of tasks.splice(0)) task(); };
  // The parent decides to move the navigation, then ChangeRemoteness calls the <browser> through its XPCOM proxy.
  page.changeStarts = loadIdentifier => {
    obs.notify(page.top, 'juggler-navigation-moved', `${loadIdentifier} 5555`);
    return browser['prepareToChangeRemoteness'].apply(browser, []);
  };
  // FinishTopContent: the context is replaced, then `DidChangeBrowserRemoteness`.
  page.changeEnds = () => {
    page.top = context();
    browser.dispatch('DidChangeBrowserRemoteness');
  };
  return page;
}

export const turns = async () => { for (let i = 0; i < 10; i++) await null; };
export const goto = page => page.handler['Page.navigate']({ frameId: 'mainframe-9', url: 'http://c.test/next' });
