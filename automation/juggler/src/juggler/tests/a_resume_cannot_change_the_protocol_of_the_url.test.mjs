// A resume of an intercepted request with a URL of another protocol, against the page network of NetworkObserver.js.
//
// The driver's URL becomes the URI of the intercepted channel, and the engine makes the replacement channel for it. For a
// URL that is not HTTP (file:, data:, about:, blob:, ftp:) that channel has no request headers, and writing the request's
// headers on it killed the browser process. The stock client refuses a change of protocol; Juggler refuses it too, for a
// client that talks to it directly, before anything touches the channel, and the request stays held.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

const Ci = { nsITransportSecurityInfo: { TLS_VERSION_1: 1, TLS_VERSION_1_1: 2, TLS_VERSION_1_2: 3, TLS_VERSION_1_3: 4 } };

const newURI = spec => ({ spec, scheme: new URL(spec).protocol.slice(0, -1) });

function load() {
  const source = fs.readFileSync(path.join(ROOT, 'NetworkObserver.js'), 'utf8').replace(/^export /gm, '');
  const scope = {
    Components: { classes: {}, interfaces: Ci, utils: {}, results: {}, manager: {}, Constructor: () => function () {} },
    ChromeUtils: { importESModule: () => ({ Helper: class {}, NetUtil: {}, ChannelEventSinkFactory: {}, newProxyInfoFor: () => null }) },
    Services: { io: { newURI } },
    dump: () => {},
  };
  vm.createContext(scope);
  vm.runInContext(source + '\n;globalThis.__names = { PageNetwork, NetworkRequest };', scope);
  return scope.__names;
}

const { PageNetwork, NetworkRequest } = load();

function held(url) {
  const resets = [];
  const request = Object.create(NetworkRequest.prototype);
  request.httpChannel = { URI: newURI(url) };
  request._interceptedChannel = { resetInterceptionWithURI: uri => resets.push(uri ? uri.spec : null) };
  const network = Object.create(PageNetwork.prototype);
  network._interceptedRequests = new Map([['7', request]]);
  return { network, resets };
}

test('a URL of another protocol is refused, the channel is not touched and the request stays held', () => {
  for (const url of ['file:///tmp/does-not-exist', 'data:text/html,a', 'about:blank', 'blob:http://a.test/x', 'ftp://a.test/x',
                     'https://a.test/']) {
    const { network, resets } = held('http://a.test/');
    assert.throws(() => network.resumeInterceptedRequest('7', url),
        { message: 'New URL must have same protocol as overridden URL' }, url);
    assert.deepEqual(resets, [], url);
    network.resumeInterceptedRequest('7');
    assert.deepEqual(resets, [null], url + ': still held, and resumed as it is');
  }
});

test('a URL that does not parse is refused the same way, and the request stays held', () => {
  for (const url of ['not a url', 'http://', '/relative']) {
    const { network, resets } = held('http://a.test/');
    assert.throws(() => network.resumeInterceptedRequest('7', url), { message: 'Invalid URL' }, url);
    assert.deepEqual(resets, [], url);
    assert.equal(network._interceptedRequests.size, 1, url);
  }
});

test('a URL of the same protocol, and no URL, resume the request', () => {
  for (const [url, expected] of [['http://b.test/x', 'http://b.test/x'], [undefined, null]]) {
    const { network, resets } = held('http://a.test/');
    network.resumeInterceptedRequest('7', url);
    assert.deepEqual(resets, [expected]);
    assert.equal(network._interceptedRequests.size, 0);
  }
});

test('a request that is not held is still the error it was', () => {
  const { network } = held('http://a.test/');
  assert.throws(() => network.resumeInterceptedRequest('8', 'file:///x'), /Cannot find request "8"/);
});
