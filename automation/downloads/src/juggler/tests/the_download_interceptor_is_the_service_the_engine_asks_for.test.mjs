// StealthDownloadIntercept (uriloader/exthandler) asks for the download
// interceptor as a service, by contract id. This test runs the REAL
// TargetRegistry.js and compares what it registers with what the C++ asks for.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { buildWorld } from './_engine.mjs';

const read = path => readFileSync(new URL('../../' + path, import.meta.url), 'utf-8');

const asked = () => {
  const m = read('uriloader/exthandler/StealthDownloadIntercept.cpp').match(/do_GetService\("([^"]+)"\)/);
  assert.ok(m, 'the engine asks for the interceptor by contract id');
  return m[1];
};

test('the interceptor the engine asks for is the one Juggler registered', () => {
  const { componentRegistrar } = buildWorld();
  const factory = componentRegistrar.factories.get(asked());
  assert.ok(factory, 'Juggler registered a factory under the contract id of the engine');
  const service = factory.createInstance('nsIDownloadInterceptor');
  assert.equal(typeof service.interceptDownloadRequest, 'function');
  assert.equal(typeof service.onDownloadComplete, 'function');
});
