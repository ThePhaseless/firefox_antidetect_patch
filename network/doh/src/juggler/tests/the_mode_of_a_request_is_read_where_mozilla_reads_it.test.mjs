// A lookup of a context with a proxy is a per-request TRR_ONLY request while the
// global network.trr.mode stays 0. Mozilla's code that decides by the mode (the
// timeout of a TRR request, the HTTPS RR upgrade, the DNS prefetch, the connection
// start, the current mode the DNS service reports) must read the mode of the REQUEST
// at the place where Mozilla reads the mode, so Mozilla's own branch is the one
// taken. This test guards that shape:
//   - the hooks are the first statement of their functions: a scope opened late, or
//     a call placed inside one of Mozilla's branches, would leave part of the
//     function on the global mode;
//   - our code copies no branch of Mozilla's canUseHTTPSRRonNetwork (a copy would be
//     a second truth that drifts from Mozilla's);
//   - the scope decides by the one decision of the session (StealthLookupGoesToSessionDoH)
//     and does not read the contexts pref itself.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');

// The first statement of a function: the first line that is neither blank nor a
// comment, after the line that opens the body (the first line of the signature,
// or later, that ends with "{").
function firstStatement(file, signature) {
  const lines = read(file).split('\n');
  const at = lines.findIndex(l => l.includes(signature));
  assert.ok(at >= 0, `${signature} is in ${file}`);
  let open = at;
  while (open < lines.length && !/\{\s*$/.test(lines[open])) open++;
  assert.ok(open < lines.length, `${signature} opens its body`);
  for (let i = open + 1; i < lines.length; i++) {
    const line = lines[i];
    if (/^\s*$/.test(line) || /^\s*(\/\/|\/\*|\*(\s|\/|$))/.test(line)) continue;
    return line;
  }
  assert.fail(`${signature} has a body`);
}

const HTTP = 'netwerk/protocol/http/nsHttpChannel.cpp';
const SCOPE_THIS = '  StealthRequestTRRModeScope trrScope(this);  // STEALTH-HOOK(network/doh)';

test('the three entry points of nsHttpChannel open the scope of the mode of their request', () => {
  for (const signature of [
    'nsHttpChannel::MaybeUseHTTPSRRForUpgrade(',
    'nsHttpChannel::BeginConnect(',
    'nsHttpChannel::MaybeStartDNSPrefetch(',
  ])
    assert.equal(firstStatement(HTTP, signature), SCOPE_THIS, signature);
});

test('the TRR request opens the scope of its record', () => {
  assert.equal(firstStatement('netwerk/dns/TRR.cpp', 'nsresult TRR::SendHTTPRequest() {'),
    '  StealthRequestTRRModeScope trrScope(mRec);  // STEALTH-HOOK(network/doh)');
});

test('the current mode of the DNS service answers by the mode of the request first', () => {
  assert.equal(firstStatement('netwerk/dns/nsDNSService2.cpp', 'nsDNSService::GetCurrentTrrMode('),
    '  if (StealthRequestTRRMode(aMode)) return NS_OK;  // STEALTH-HOOK(network/doh)');
});

test('the timeout of a TRR request asks the mode of the request first', () => {
  assert.equal(firstStatement('netwerk/dns/TRRService.cpp', 'uint32_t TRRService::GetRequestTimeout() {'),
    '  if (StealthRequestResolverMode(mMode) == nsIDNSService::MODE_TRRONLY) {  // STEALTH-HOOK(network/doh)');
});

test('our code copies no branch of canUseHTTPSRRonNetwork', () => {
  const copied = /network_http_happy_eyeballs_enabled|GetDNS_HTTPS|IsConfirmed|network_dns_force_use_https_rr/;
  for (const file of ['netwerk/dns/StealthRequestTRRMode.cpp', 'netwerk/dns/StealthRequestTRRMode.h'])
    assert.doesNotMatch(read(file), copied, file);
});

test('the scope decides by the one decision of the session', () => {
  const text = read('netwerk/dns/StealthRequestTRRMode.cpp');
  assert.match(text, /StealthLookupGoesToSessionDoH/);
  assert.doesNotMatch(text, /network_trr_stealth_roads/);
});
