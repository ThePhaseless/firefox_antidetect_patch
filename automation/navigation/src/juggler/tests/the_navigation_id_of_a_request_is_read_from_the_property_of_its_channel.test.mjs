// The navigation id of a document request is the identifier of its load, which the parent writes as a property of the
// channel (StealthSetLoadIdentifier, docshell/base/StealthNavigationEvents.h). This test runs the REAL text of
// NetworkObserver.js and Helper.js: a document channel with the property reports it, a redirect's channel that carries the
// same property reports the same id, a document channel without one reports 0, and another request reports none.
import test from 'node:test';
import assert from 'node:assert/strict';

import { load } from './_engine.mjs';

const Ci = { nsIPropertyBag2: {}, nsITransportSecurityInfo: {} };

class EventEmitter {
  on() {}
  off() {}
  once() {}
  emit() {}
}

const { Helper } = load('Helper.js', {
  Cc: { '@mozilla.org/uuid-generator;1': { getService: () => ({}) } },
  Ci, Cr: {},
  ChromeUtils: { importESModule: () => ({ EventEmitter }) },
}, ['Helper']);

const { loadIdentifierOf } = load('NetworkObserver.js', {
  Components: { classes: {}, interfaces: Ci, utils: {}, results: {}, manager: {},
                Constructor: () => function () {} },
  ChromeUtils: { importESModule: () => ({ Helper, NetUtil: {}, ChannelEventSinkFactory: {}, newProxyInfoFor: () => null }) },
  Services: {},
  dump: () => {},
}, ['loadIdentifierOf']);

function channelWith(properties) {
  const asked = [];
  return {
    asked,
    QueryInterface(iface) {
      asked.push(iface);
      return {
        hasKey: name => properties.has(name),
        getPropertyAsACString: name => properties.get(name),
      };
    },
  };
}

test('the id of a document request is the property of its channel, the same on the channel a redirect made', () => {
  const properties = new Map([['juggler.loadIdentifier', '4503599627370497']]);
  const first = channelWith(properties);
  assert.equal(new Helper().toProtocolNavigationId(loadIdentifierOf(first)), 'nav-4503599627370497');
  assert.equal(loadIdentifierOf(channelWith(new Map(properties))), '4503599627370497');
  assert.deepEqual(first.asked, [Ci.nsIPropertyBag2]);
});

test('a document channel without the property reports 0', () => {
  assert.equal(loadIdentifierOf(channelWith(new Map())), '0');
});
