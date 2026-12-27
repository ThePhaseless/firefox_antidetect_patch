// The name of an HTTP or HTTPS proxy that is not transparent is looked up with one key for the road, not one for each page: the three
// reads of DnsAndConnectSocket.cpp that name the host of the transport give the attributes of the origin through StealthProxyNameAttributes
// (StealthProxyName.h, a pure function run by the gtest suite StealthProxyName). The real lookup (TransportSetup::ResolveHost) and the two
// reads of the cache alone (SetupDnsFlags, TransportSetup::SetupStreams) must use the same key: a read of the cache under another key
// does not find the record the lookup made, and the flag of the IP hint changes.
//
// Source guards: each test goes red when its one line of hook goes, and the last one when a fourth place takes the function.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const HTTP = 'netwerk/protocol/http/';
const SOCKET = `${HTTP}DnsAndConnectSocket.cpp`;
const HOOK = '// STEALTH-HOOK(network/doh)';

// The text of a function from its signature to the closing brace at column 0.
function body(text, signature) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  return text.slice(from, text.indexOf('\n}\n', from) + 3);
}

test('SetupDnsFlags reads the cache of the name of the transport with the key of the proxy name', () => {
  const fn = body(read(SOCKET), 'nsresult DnsAndConnectSocket::SetupDnsFlags(ConnectionEntry* ent) {');
  assert.ok(
    fn.includes(`dns->ResolveNative(\n        mPrimaryTransport.mHost, nsIDNSService::RESOLVE_OFFLINE,\n        StealthProxyNameAttributes(mProxyNotTransparent, mConnInfo->GetOriginAttributes()), getter_AddRefs(record));  ${HOOK}`),
    'the attributes of the cache read are the key of the proxy name'
  );
  assert.equal(fn.match(/StealthProxyNameAttributes\(/g).length, 1);
});

test('TransportSetup::SetupStreams reads the cache of the name of the host with the key of the proxy name', () => {
  const fn = body(read(SOCKET), 'nsresult DnsAndConnectSocket::TransportSetup::SetupStreams(');
  assert.ok(
    fn.includes(`dns->ResolveNative(mHost, nsIDNSService::RESOLVE_OFFLINE,\n                            StealthProxyNameAttributes(dnsAndSock->mProxyNotTransparent, dnsAndSock->mConnInfo->GetOriginAttributes()),  ${HOOK}\n                            getter_AddRefs(record));`),
    'the attributes of the cache read are the key of the proxy name'
  );
  assert.equal(fn.match(/StealthProxyNameAttributes\(/g).length, 1);
});

test('TransportSetup::ResolveHost looks the name up with the key of the proxy name', () => {
  const fn = body(read(SOCKET), 'nsresult DnsAndConnectSocket::TransportSetup::ResolveHost(');
  assert.ok(
    fn.includes(`dns->AsyncResolveNative(\n        mHost, nsIDNSService::RESOLVE_TYPE_DEFAULT,\n        mDnsFlags | nsIDNSService::RESOLVE_WANT_RECORD_ON_ERROR, nullptr,\n        dnsAndSock, gSocketTransportService,\n        StealthProxyNameAttributes(dnsAndSock->mProxyNotTransparent, dnsAndSock->mConnInfo->GetOriginAttributes()),  ${HOOK}\n        getter_AddRefs(mDNSRequest));`),
    'the attributes of the lookup are the key of the proxy name'
  );
  assert.equal(fn.match(/StealthProxyNameAttributes\(/g).length, 1);
});

test('the function of the key is read in these three places of Mozilla and in no other file of netwerk but ours', () => {
  const OURS = new Set([`${HTTP}StealthProxyName.h`, `${HTTP}StealthConnectTarget.h`, 'netwerk/test/gtest/TestStealthProxyName.cpp']);
  const found = [];
  (function walk(dir) {
    for (const entry of fs.readdirSync(path.join(TREE, dir), { withFileTypes: true })) {
      const rel = `${dir}/${entry.name}`;
      if (entry.isDirectory()) walk(rel);
      else if (/\.(cpp|h|cc|mm)$/.test(entry.name) && !OURS.has(rel)) {
        const n = (read(rel).match(/StealthProxyNameAttributes\(/g) || []).length;
        if (n) found.push(`${rel}:${n}`);
      }
    }
  })('netwerk');
  assert.deepEqual(found, [`${SOCKET}:3`]);
});
