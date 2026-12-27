// A channel of a context that has a proxy never goes out DIRECT because the lookup of its proxy failed. nsHttpChannel fails over
// to DIRECT when proxy resolution fails ("we just failover to DIRECT", nsHttpChannel::OnProxyAvailable) and when the lookup cannot
// start; only a DoH request was exempt (StealthTRRFailClosed, network/doh). The same two tagged lines now ask
// StealthProxyIsMandatory, which is true for a DoH request (as before) and for a channel whose user context is in the declared
// roads of the contexts that have a proxy (network.trr.stealth.roads, the registry the resolver follows for names). A context without a proxy
// keeps upstream's failover. This covers the CONNECT-only channel of the HTTP-proxy road of a TCP socket of a PeerConnection
// (WebrtcTCPSocket::OpenWithHttpProxy), which does its own second lookup.
//
// No Mozilla line is added: only the third argument of the two existing tagged calls changes. Behaviour of the rule:
// netwerk/test/gtest/TestStealthSessionResolver.cpp.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const CHANNEL = 'netwerk/protocol/http/nsHttpChannel.cpp';
const ASK = 'StealthProxyIsMandatory(LoadIsTRRServiceChannel(), mLoadInfo.get())';

test('the only fail-closed rules of nsHttpChannel are the two templates of our header, and both ask whether the proxy is mandatory, not only whether the channel is a DoH one', () => {
  const header = read('netwerk/ipc/StealthTRRContext.h');
  assert.doesNotMatch(read(CHANNEL), /StealthTRRFailClosed\(/, 'a fail-closed call made in Mozilla\'s file, outside the templates');
  for (const name of ['StealthChannelProxyLookup', 'StealthChannelOnProxyAnswer']) {
    const fn = header.match(new RegExp(`${name}\\(ChannelT\\* aChannel[\\s\\S]*?\\n}\\n`))[0];
    assert.ok(fn.includes('StealthProxyIsMandatory(isTRR, loadInfo.get())'), `${name} ignores the context: ${fn}`);
    assert.equal(fn.split('StealthTRRFailClosed(').length - 1, 1, name);
  }
});

test('the one call of ResolveProxy in MaybeResolveProxyAndBeginConnect is wrapped, so the lookup that cannot start and the failed status are both covered, before the DIRECT road is taken', () => {
  const text = read(CHANNEL);
  const start = text.slice(text.indexOf('void nsHttpChannel::MaybeResolveProxyAndBeginConnect()'));
  const wrapped = start.indexOf('NS_SUCCEEDED(StealthChannelProxyLookup(this, ResolveProxy()))');
  assert.ok(wrapped > 0, 'the lookup is not given to the rule');
  assert.equal(start.slice(0, start.indexOf('\n}\n')).split('ResolveProxy()').length - 1, 1, 'a second, bare call of ResolveProxy');
  assert.ok(wrapped < start.indexOf('rv = BeginConnect();'));
  const proxy = text.slice(text.indexOf('nsHttpChannel::OnProxyAvailable('));
  const hook = 'if (StealthChannelOnProxyAnswer(this, status, pi)) return NS_OK;  // STEALTH-HOOK(network/doh)';
  assert.ok(proxy.indexOf(hook) > 0 && proxy.indexOf(hook) < proxy.indexOf('if (NS_SUCCEEDED(status)) {\n    mProxyInfo = pi;'),
    'the status is used before the rule');
});

test('no Mozilla line is added to nsHttpChannel.cpp: it keeps its nine tagged lines', () => {
  const text = read(CHANNEL);
  assert.ok(text.split('\n').filter(l => /STEALTH-HOOK\(/.test(l)).length <= 9);
  assert.equal(text.match(/\n#include [^\n]*STEALTH-HOOK/g).length, 1, 'a new include');
  assert.doesNotMatch(text, /StealthSessionResolver\.h/);
  let diff = null;
  try {
    diff = execFileSync('git', ['diff', '-U0', 'FIREFOX_159_0_RELEASE', '--', CHANNEL],
      { cwd: TREE, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'] });
  } catch (e) {
    diff = null;
  }
  if (diff) {
    const added = diff.split('\n').filter(l => l.startsWith('+') && !l.startsWith('+++')).length;
    // The nine tagged lines and the blank line after the include. The ceiling is the one of tools/hook-budget.json of the series for
    // netwerk/protocol/http/nsHttpChannel.cpp|network/doh: 10, the 4 of main plus the raises of tools/hook-budget-raises.json: +1 the strategy
    // of the DNS of the origin (ComputeProxyDNSStrategy), +1 the HTTPS record inside a tunnel of the session (BeginConnect), +3 the scopes of
    // the TRR mode of the request (MaybeUseHTTPSRRForUpgrade, BeginConnect, MaybeStartDNSPrefetch), +1 Happy Eyeballs through the SOCKS5
    // proxy of the session (canUseHappyEyeballs in BeginConnect).
    assert.ok(added <= 10, `${added} lines of ours in nsHttpChannel.cpp, the ceiling is 10`);
  }
});

test('the rule is declared in the header the channel already includes and defined next to the parser of the list', () => {
  const header = read('netwerk/ipc/StealthTRRContext.h');
  assert.match(header, /bool StealthProxyIsMandatory\(bool aIsTRRServiceChannel, uint32_t aUserContextId,\s+const nsACString& aRoads\);/);
  assert.match(header, /bool StealthProxyIsMandatory\(bool aIsTRRServiceChannel, nsILoadInfo\* aLoadInfo\);/);
  const code = read('netwerk/dns/StealthSessionResolver.cpp');
  assert.match(code, /bool StealthProxyIsMandatory\(bool aIsTRRServiceChannel, uint32_t aUserContextId,\s+const nsACString& aRoads\) \{\n  return aIsTRRServiceChannel \|\|\n\s+StealthContextHasProxy\(aUserContextId, aRoads\);\n\}/);
  const fn = code.match(/bool StealthProxyIsMandatory\(bool aIsTRRServiceChannel, nsILoadInfo\* aLoadInfo\) \{[\s\S]*?\n}\n/)[0];
  assert.match(fn, /StealthDeclaredRoads\(\)/);
  assert.match(fn, /aLoadInfo \? aLoadInfo->GetOriginAttributes\(\)\.mUserContextId : 0/);
  assert.match(code, /#include "mozilla\/net\/StealthTRRContext\.h"/);
});

test('the rule is true for a DoH channel whatever the list says, so what was covered stays covered', () => {
  const code = read('netwerk/dns/StealthSessionResolver.cpp');
  const fn = code.match(/bool StealthProxyIsMandatory\(bool aIsTRRServiceChannel, nsILoadInfo\* aLoadInfo\) \{[\s\S]*?\n}\n/)[0];
  assert.match(fn, /if \(aIsTRRServiceChannel\) \{\n    return true;\n  \}/);
  const test = read('netwerk/test/gtest/TestStealthSessionResolver.cpp');
  assert.match(test, /StealthProxyIsMandatory\(true, 0, ""_ns\)/);
  assert.match(test, /StealthProxyIsMandatory\(false, 7, "6=socks5,name,address,v4,v6:2001:db8::1"_ns\)\)/);
});
