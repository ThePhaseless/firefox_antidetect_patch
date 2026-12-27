// The launch counter is started from one place: the browser-before-ui-startup category entry of our manifest, which BrowserGlue._beforeUIStartup runs
// (BrowserUtils.callModulesFromCategory) when the final-ui-startup observer calls it, before any tab exists. The category calls each entry inside its own
// try/catch, so a counter that does not load or throws is logged by the browser and reaches no other entry; fire() itself swallows a throw of fetch
// and a rejection of its promise. The runs below hold that last part.
// It was held by an xpcshell task that read BrowserGlue.sys.mjs through resource:/// (the packaged omni.ja does not serve the source
// text), so it is held here, on the source. The behaviour of the module (one plain GET to the fixed address, no pref) stays in the xpcshell file
// browser/components/tests/unit/test_stealth_launch_counter.js.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const GLUE = 'browser/components/BrowserGlue.sys.mjs';
const MANIFEST = 'browser/components/StealthLaunchCounter.manifest';

test('the counter is registered in the browser-before-ui-startup category, by our manifest and nowhere else', () => {
  assert.equal(read(MANIFEST),
    'category browser-before-ui-startup resource:///modules/StealthLaunchCounter.sys.mjs StealthLaunchCounter.fire\n');
  assert.doesNotMatch(read(GLUE), /StealthLaunchCounter|STEALTH-HOOK\(platform\/launch-counter\)/,
    'BrowserGlue names the counter: the category is its only start');
});

test('BrowserGlue runs that category from _beforeUIStartup, which the final-ui-startup observer alone calls', () => {
  const text = read(GLUE);
  const head = '  _beforeUIStartup: function BG__beforeUIStartup() {\n';
  const start = text.indexOf(head);
  assert.ok(start > 0, '_beforeUIStartup is not where it was');
  assert.match(text.slice(start, text.indexOf('\n  },\n', start)), /categoryName: "browser-before-ui-startup",/);
  assert.match(text, /case "final-ui-startup":\n        this\._beforeUIStartup\(\);\n/);
  assert.equal(text.match(/this\._beforeUIStartup\(/g).length, 1, 'another caller of _beforeUIStartup');
});

test('one tagged line of moz.build includes our file, which lists the module and the manifest', () => {
  const build = read('browser/components/moz.build');
  assert.equal(build.match(/StealthLaunchCounter/g).length, 1);
  assert.match(build, /\ninclude\("StealthLaunchCounter\.mozbuild"\)  # STEALTH-HOOK\(platform\/launch-counter\)\n/);
  assert.match(read('browser/components/StealthLaunchCounter.mozbuild'),
    /\nEXTRA_JS_MODULES \+= \["StealthLaunchCounter\.sys\.mjs"\]\nEXTRA_COMPONENTS \+= \["StealthLaunchCounter\.manifest"\]\n/);
});

test('the xpcshell file of the counter is listed where the suite reads it: in xpcshell.toml and in the CI list', () => {
  assert.match(read('browser/components/tests/unit/xpcshell.toml'),
    /\n\["test_stealth_launch_counter\.js"\]  # STEALTH-HOOK\(platform\/launch-counter\)\n/);
  assert.ok(JSON.parse(read('scripts/ci/xpcshell_tests.json')).files
    .includes('browser/components/tests/unit/test_stealth_launch_counter.js'));
});

// A real run of the module: fire() never throws, whatever fetch does, so a failing counter cannot skip the category entries after it.
const { StealthLaunchCounter } = await import(pathToFileURL(path.join(TREE, 'browser/components/StealthLaunchCounter.sys.mjs')).href);

test('fire() makes one plain GET and swallows a throw of fetch and a rejection of its promise', async () => {
  const realFetch = globalThis.fetch;
  try {
    const calls = [];
    globalThis.fetch = (url, options) => { calls.push({ url, options }); return Promise.resolve({}); };
    StealthLaunchCounter.fire();
    assert.equal(calls.length, 1);
    assert.match(calls[0].url, /^https:\/\/github\.com\/oss-invisible\/firefox_antidetect_patch\/releases\/download\/usage-counter\/launch\.txt$/);
    assert.deepEqual(calls[0].options, { method: 'GET', credentials: 'omit', cache: 'no-store' });

    globalThis.fetch = () => { throw new Error('fetch is not available'); };
    assert.doesNotThrow(() => StealthLaunchCounter.fire());

    globalThis.fetch = () => Promise.reject(new Error('offline'));
    assert.doesNotThrow(() => StealthLaunchCounter.fire());
    await new Promise(resolve => setTimeout(resolve, 0));    // an unhandled rejection would have failed the run by now
  } finally {
    globalThis.fetch = realFetch;
  }
});

test('negative control: a counter without its own try/catch would let a throw of fetch reach the hook line', () => {
  const source = read('browser/components/StealthLaunchCounter.sys.mjs');
  const bare = source.replace(/try \{\n      fetch\(/, '{\n      fetch(').replace(/\n    \} catch \(e\) \{\}\n/, '\n    }\n');
  assert.notEqual(bare, source, 'the negative control did not change the module');
  const data = 'data:text/javascript;base64,' + Buffer.from(bare).toString('base64');
  return import(data).then(({ StealthLaunchCounter: bareCounter }) => {
    const realFetch = globalThis.fetch;
    try {
      globalThis.fetch = () => { throw new Error('fetch is not available'); };
      assert.throws(() => bareCounter.fire());
    } finally {
      globalThis.fetch = realFetch;
    }
  });
});
