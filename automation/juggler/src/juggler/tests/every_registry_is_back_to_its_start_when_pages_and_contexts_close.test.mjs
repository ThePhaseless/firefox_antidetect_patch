// Every registry of the Juggler parent process is back to its starting size once the pages and the contexts that
// filled it are closed.
//
// One real TargetRegistry (its real constructor, so pages are born by its TabOpen listener and die by its TabClose /
// onCloseWindow listeners), one real NetworkObserver whose `_targetRegistry` is that registry, real PageTarget,
// BrowserContext, ContentMux, SimpleChannel, PageNetwork, NetworkRequest, ResponseStorage, GoneContexts, TrrPrefs,
// SessionRoute and StealthCursor, on the fakes of _engine.mjs (the engine side).
//
// Scenario (run once, then one test() per assertion, so every assertion is reported whatever the others do):
//   start sizes -> 3 contexts (2 with a proxy of their own), one page each, a root actor on each page ->
//   per context: grantPermissions, setIgnoreHTTPSErrors, request interception, one request held by interception, one
//   request in flight that never stops, one request completed with its body stored, one navigation -> close the
//   pages, destroy the contexts -> setInitScripts on a disposed page -> let the tasks settle -> sizes.
//
// Structure only: no timing assertion, no memory size.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { buildWorld } from './_engine.mjs';

const unhandled = [];
process.on('unhandledRejection', error => unhandled.push(error));

const settle = async (rounds = 20) => {
  for (let i = 0; i < rounds; i++)
    await new Promise(resolve => setTimeout(resolve, 0));
};

const world = buildWorld();
const { engine, registry, observer, PageNetwork, GoneContexts } = world;

// ---- the registries, as {size, left: [labels]} ------------------------------------------------------------------

const ROWS = [
  ['TR._browserToTarget', 'TargetRegistry._browserToTarget'],
  ['TR._browserIdToTarget', 'TargetRegistry._browserIdToTarget'],
  ['TR._rootActors', 'TargetRegistry._rootActors'],
  ['TR._browserContextIdToBrowserContext', 'TargetRegistry._browserContextIdToBrowserContext'],
  ['TR._userContextIdToBrowserContext', 'TargetRegistry._userContextIdToBrowserContext'],
  ['CM._endpoints', 'ContentMux._endpoints (total over every mux)'],
  ['NO._channelToRequest', 'NetworkObserver._channelToRequest'],
  ['NO._expectedRedirect', 'NetworkObserver._expectedRedirect'],
  ['sharedData', "Services.ppmm.sharedData keys 'juggler:*'"],
  ['perms', 'Services.perms entries'],
  ['certOverride', 'cert-override map (userContextId -> bool)'],
  ['gone', 'GoneContexts records (entries())'],
];

function measure(muxes) {
  const entry = left => ({ size: left.length, left });
  return {
    'TR._browserToTarget': entry([...registry._browserToTarget.keys()].map(b => `browser#${b.browsingContext.browserId}`)),
    'TR._browserIdToTarget': entry([...registry._browserIdToTarget.keys()].map(String)),
    'TR._rootActors': entry([...registry._rootActors.keys()]),
    'TR._browserContextIdToBrowserContext': entry([...registry._browserContextIdToBrowserContext.keys()].map(k => k === undefined ? 'default' : `ctx ${k.slice(0, 8)}`)),
    'TR._userContextIdToBrowserContext': entry([...registry._userContextIdToBrowserContext.keys()].map(String)),
    'CM._endpoints': entry(muxes.flatMap(({ label, mux }) => [...mux._endpoints.keys()].map(rootId => `${label}/root-${rootId}`))),
    'NO._channelToRequest': entry([...observer._channelToRequest.values()].map(nr => `request ${nr.requestId} ${nr.httpChannel.URI.spec}`)),
    'NO._expectedRedirect': entry([...observer._expectedRedirect.keys()].map(String)),
    'sharedData': entry([...engine.sharedData.data.keys()].filter(key => key.startsWith('juggler:'))),
    'perms': entry([...engine.perms.entries.keys()]),
    'certOverride': entry([...engine.certOverride.perUserContext].map(([id, value]) => `userContextId ${id}=${value}`)),
    'gone': entry(GoneContexts.entries().map(e => `userContextId ${e.userContextId}`)),
  };
}

// ---- a walk over the fields, to say what keeps an object reachable ------------------------------------------------

// Fields, Map entries, Set members and array items; closures are not walked. Objects of the vm realms are told apart
// by their tag, not by instanceof.
function* children(object) {
  const tag = Object.prototype.toString.call(object).slice(8, -1);
  if (tag === 'Map') {
    for (const [key, value] of Map.prototype.entries.call(object)) {
      yield [`[key ${describe(key)}]`, key];
      yield [`[${describe(key)}]=${describe(value)}`, value];
    }
    return;
  }
  if (tag === 'Set') {
    for (const value of Set.prototype.values.call(object))
      yield [`{${describe(value)}}`, value];
    return;
  }
  if (tag === 'WeakMap' || tag === 'WeakSet' || tag === 'Promise')
    return;
  for (const key of Reflect.ownKeys(object)) {
    const descriptor = Object.getOwnPropertyDescriptor(object, key);
    if (descriptor && 'value' in descriptor)
      yield [String(key), descriptor.value];
  }
}

function describe(value) {
  if (value === null || typeof value !== 'object')
    return String(value);
  if (value.requestId !== undefined)
    return `${value.constructor.name} ${value.requestId}`;
  if (value.channelId !== undefined)
    return `channel#${value.channelId}`;
  return value.constructor ? value.constructor.name : 'object';
}

// The shortest chain of fields from one of `roots` ({name: object}) to an object that `isWanted` accepts, or null.
function chainTo(roots, isWanted) {
  const seen = new Set();
  const queue = [];
  for (const [name, root] of Object.entries(roots)) {
    seen.add(root);
    queue.push({ object: root, path: [name] });
  }
  for (let head = 0; head < queue.length && queue.length < 300000; head++) {
    const { object, path } = queue[head];
    if (isWanted(object))
      return path.join(' -> ');
    for (const [label, child] of children(object)) {
      if (child === null || typeof child !== 'object' || seen.has(child))
        continue;
      seen.add(child);
      queue.push({ object: child, path: [...path, label] });
    }
  }
  return null;
}

// ---- the scenario ----------------------------------------------------------------------------------------------

// The road of a proxy of a context, as the command carries it: the forms all accepted, IPv4 and no IPv6, no UDP.
const PROXY_ROAD = {
  forms: { name: 'accepted', address: 'accepted', port_80: 'accepted' },
  exit: { v4: true, v6: null, udp: 'none' },
};

const run = { pages: [], muxes: [], disposedTargets: new Set(), error: undefined };

async function scenario() {
  const { Services, Ci } = world;
  run.start = measure(run.muxes);

  for (let i = 0; i < 3; i++) {
    // The registry's own create path: a real BrowserContext and a container identity.
    const context = registry.createBrowserContext(false);
    // Two of the three contexts have a proxy of their own (GoneContexts keeps exactly those).
    if (i < 2)
      context.setProxy({ type: 'socks', host: `proxy${i}.example.test`, port: 1080, bypass: [], road: PROXY_ROAD });
    // EXTRA: puts the context's sharedData key in place, so that the key's removal at destroy is an assertion (S1 #26).
    await context.setInitScripts([`// context ${i}`]);

    const window = await engine.openWindow();
    let content;
    // The root actor comes first (TargetRegistry.js:220-223), through the registry's own entry point (JugglerFrameParent
    // calls it); the TabOpen listener of the registry then builds the PageTarget and binds the actor.
    const tab = window.gBrowser.openTab(context.userContextId, browser => {
      content = engine.newContent(browser.browsingContext, `page${i}`);
      registry.onActorCreated(content.actor, browser.browsingContext.browserId, browser.browsingContext.id);
    });
    const browser = tab.linkedBrowser;
    const bc = browser.browsingContext;
    const target = registry.targetForBrowserId(bc.browserId);
    if (!target)
      throw new Error(`no PageTarget for browser ${bc.browserId} after TabOpen`);
    run.muxes.push({ label: `page${i}`, mux: target._contentMux });
    run.disposedTargets.add(target);
    await settle(5);

    const origin = `https://site${i}.test`;
    await context.grantPermissions(origin, ['geolocation']);
    context.setIgnoreHTTPSErrors(true);
    // EXTRA: puts the page's sharedData key in place (S1 #21): the key is deleted by dispose.
    await target.setInitScripts([`// page ${i}`]);

    const pageNetwork = PageNetwork.forPageTarget(target);
    const pageListener = { onStartRequest() {}, onDataAvailable() {}, onStopRequest() {} };
    const open = (name, extra = {}) => engine.newChannel({
      url: `${origin}/${name}`, browsingContext: bc, userContextId: context.userContextId, listener: pageListener, ...extra,
    });
    const reach = channel => {
      Services.obs.notifyObservers(channel, 'http-on-modify-request');
      return engine.offerToInterceptController(channel);
    };

    // One request that completes: start, data, stop, so that ResponseStorage.addResponseBody runs.
    const done = open('done');
    reach(done);
    done.listener.onStartRequest(done);
    done.listener.onDataAvailable(done, { data: 'response body' }, 0, 13);
    done.listener.onStopRequest(done, 0);
    // One request in flight that never receives onStopRequest.
    const inflight = open('inflight');
    reach(inflight);
    inflight.listener.onStartRequest(inflight);
    // Request interception, then one request held by it (PageNetwork._interceptedRequests).
    pageNetwork.enableRequestInterception();
    const held = open('held');
    const interceptedChannel = reach(held);
    if (!interceptedChannel)
      throw new Error('the held request was not intercepted: the interception path did not run');
    if (pageNetwork._interceptedRequests.size !== 1)
      throw new Error('the held request is not in PageNetwork._interceptedRequests');

    // One navigation of the top frame: the web progress listener TargetRegistry installed calls _onNavigated.
    for (const listener of [...browser.progressListeners])
      listener.onLocationChange({ isTopLevel: true }, null, { spec: `${origin}/page` });

    run.pages.push({ i, context, target, pageNetwork, window, held, inflight, done });
  }
  await settle();
  run.afterOpen = measure(run.muxes);
  run.proxied = run.pages.filter(p => p.context._proxy).length;

  // Close through the real paths: PageTarget.close -> removeTab -> (window closes with its last tab) -> onCloseWindow
  // -> onTabCloseListener -> PageTarget.dispose; then BrowserContext.destroy.
  for (const { target } of run.pages)
    target.close();
  await settle();
  run.afterPages = measure(run.muxes);
  for (const { context } of run.pages)
    await context.destroy();
  await settle();

  // After dispose: the setter that writes sharedData, the way a late command of the client does.
  await run.pages[0].target.setInitScripts(['// late']).catch(error => { run.lateSetInitScriptsError = error; });
  await settle(30);
  run.after = measure(run.muxes);

  // EXTRA, after the sizes above were taken: the call TabOpen leaves un-awaited (updateViewportSize), arriving
  // after the page is gone, is routed to the main root and asks the mux for its endpoint.
  run.pages[1].target.updateViewportSize().catch(error => { run.lateViewportError = error; });
  await settle(30);
  run.afterLate = measure(run.muxes);
}

try {
  await scenario();
} catch (error) {
  run.error = error;
}

// ---- what the global network observer still reaches --------------------------------------------------------------

function networkReach() {
  const live = [...observer._channelToRequest.values(), ...observer._expectedRedirect.values()];
  const disposed = pn => pn && pn._target && pn._target._disposed === true && run.disposedTargets.has(pn._target);
  const networks = [...new Set(live.map(nr => nr._pageNetwork).filter(disposed))];
  const pageOf = pn => `page${run.pages.find(p => p.pageNetwork === pn || p.target === pn._target)?.i}`;
  const held = [];
  const bodies = [];
  for (const page of run.pages) {
    for (const nr of page.pageNetwork._interceptedRequests.values())
      held.push(`${pageOf(page.pageNetwork)} request ${nr.requestId}`);
    for (const [requestId, response] of page.pageNetwork._responseStorage._responses) {
      // An entry holds the length of its body on disk (`size`); before the bodies went to disk it held the string itself.
      const held = response.size || (response.body && response.body.length);
      if (held)
        bodies.push(`${pageOf(page.pageNetwork)} request ${requestId} (${held} bytes)`);
    }
  }
  // The roots that outlive a page: the observer's two maps, then everything else a registry or a service of the
  // engine holds. A disposed target or network found from none of them is held by nothing but this test.
  const roots = {
    'NO._channelToRequest': observer._channelToRequest,
    'NO._expectedRedirect': observer._expectedRedirect,
    'registry': registry,
    'sharedData': engine.sharedData.data,
    'perms': engine.perms.entries,
    'GoneContexts': GoneContexts.entries(),
  };
  const chain = isWanted => chainTo(roots, isWanted) || 'NONE: no root that outlives the page reaches it (fields walked, closures not)';
  const pageNetworks = new Set(run.pages.map(p => p.pageNetwork));
  const heldRequests = new Set(run.pages.flatMap(p => [...p.pageNetwork._interceptedRequests.values()]));
  const storagesWithBodies = new Set(run.pages.map(p => p.pageNetwork._responseStorage)
      .filter(storage => [...storage._responses.values()].some(response => response.size || (response.body && response.body.length))));
  return {
    networks: networks.map(pageOf),
    networksChain: chain(object => pageNetworks.has(object)),
    held,
    heldChain: chain(object => heldRequests.has(object)),
    bodies,
    bodiesChain: chain(object => storagesWithBodies.has(object)),
  };
}

// ---- the log ----------------------------------------------------------------------------------------------------

function printTable() {
  if (!run.after)
    return;
  const lines = [];
  lines.push(`${'registry'.padEnd(52)} start  open  pages-closed  after`);
  for (const [id, title] of ROWS)
    lines.push(`${title.padEnd(52)} ${String(run.start[id].size).padStart(5)} ${String(run.afterOpen[id].size).padStart(5)} ${String(run.afterPages[id].size).padStart(13)} ${String(run.after[id].size).padStart(6)}`);
  const reach = networkReach();
  lines.push(`${'PageNetworks of disposed targets reachable from NO'.padEnd(52)} ${String(0).padStart(5)} ${'-'.padStart(5)} ${'-'.padStart(13)} ${String(reach.networks.length).padStart(6)}`);
  lines.push(`${'intercepted requests left in those PageNetworks'.padEnd(52)} ${String(0).padStart(5)} ${'-'.padStart(5)} ${'-'.padStart(13)} ${String(reach.held.length).padStart(6)}`);
  lines.push(`${'stored response bodies left in those PageNetworks'.padEnd(52)} ${String(0).padStart(5)} ${'-'.padStart(5)} ${'-'.padStart(13)} ${String(reach.bodies.length).padStart(6)}`);
  lines.push(`extra: CM._endpoints after a late updateViewportSize on a disposed page: ${run.afterLate ? run.afterLate['CM._endpoints'].size : 'not run'}`);
  lines.push(`unhandled promise rejections seen: ${unhandled.length}${unhandled.length ? ' (' + [...new Set(unhandled.map(e => String(e && e.message || e).slice(0, 90)))].join(' | ') + ')' : ''}`);
  console.log('\n' + lines.join('\n') + '\n');
}
printTable();

// ---- the assertions ---------------------------------------------------------------------------------------------

const scenarioReached = what => {
  if (!run[what])
    assert.fail(`the scenario did not reach "${what}": ${run.error ? run.error.stack : 'no error recorded'}`);
};

test('the scenario ran to the end (3 contexts, 3 pages, closed, late setInitScripts)', () => {
  assert.equal(run.error, undefined, run.error && run.error.stack);
  assert.equal(run.pages.length, 3);
});

for (const [id, title] of ROWS) {
  if (id === 'gone')
    continue;
  test(`${title}: back to its starting size`, () => {
    scenarioReached('after');
    const { start, after } = run;
    assert.equal(after[id].size, start[id].size,
        `${title}: start ${start[id].size}, after ${after[id].size}; entries left: [${after[id].left.join(', ')}]`);
  });
}

test('a setter that arrives for a disposed page is refused, not written', () => {
  scenarioReached('after');
  assert.match(String(run.lateSetInitScriptsError && run.lateSetInitScriptsError.message), /already disposed/,
      'setInitScripts on a disposed page answered no error: it wrote the key dispose() had deleted');
});

test('GoneContexts: grew by exactly the number of proxied contexts (2)', () => {
  scenarioReached('after');
  const grew = run.after.gone.size - run.start.gone.size;
  assert.equal(grew, 2, `GoneContexts grew by ${grew}; records: [${run.after.gone.left.join(', ')}]`);
});

test('NetworkObserver reaches no PageNetwork of a disposed target (from _channelToRequest / _expectedRedirect values)', () => {
  scenarioReached('after');
  const reach = networkReach();
  assert.equal(reach.networks.length, 0,
      `${reach.networks.length} PageNetwork(s) of disposed targets reachable: [${reach.networks.join(', ')}]; chain: ${reach.networksChain}`);
});

test('no intercepted request is left in the PageNetworks of the disposed targets', () => {
  scenarioReached('after');
  const reach = networkReach();
  assert.equal(reach.held.length, 0,
      `${reach.held.length} intercepted request(s) left: [${reach.held.join(', ')}]; chain from a root that outlives the page: ${reach.heldChain}`);
});

test('no response body is left in the ResponseStorage of the disposed targets', () => {
  scenarioReached('after');
  const reach = networkReach();
  assert.equal(reach.bodies.length, 0,
      `${reach.bodies.length} stored body(ies) left: [${reach.bodies.join(', ')}]; chain from a root that outlives the page: ${reach.bodiesChain}`);
});

// EXTRA, after the sizes above: not part of the numbered scenario.
test('extra: a command routed to the main root, arriving after dispose, does not re-create a mux endpoint', () => {
  scenarioReached('afterLate');
  assert.equal(run.afterLate['CM._endpoints'].size, run.start['CM._endpoints'].size,
      `endpoints after a late updateViewportSize on a disposed page: [${run.afterLate['CM._endpoints'].left.join(', ')}]`);
});

test('the name of an <iframe> said by its embedder is kept until its browsing context is discarded', () => {
  registry.onFrameNamed(4242, 'pay');
  registry.onFrameNamed(4242, 'renamed');
  assert.equal(registry._frameNames.get(4242), 'renamed');
  world.Services.obs.notifyObservers({ id: 4242, browserId: 999 }, 'browsing-context-discarded');
  assert.equal(registry._frameNames.has(4242), false);
});
