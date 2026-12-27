// The modules of the JugglerFrame actor are loaded when a content process is born, not at its first document: loaded there they ran between a page's responseEnd and
// its DOMContentLoaded (profile of the first load of a process), a time the page reads and retail does not spend.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { load } from './_engine.mjs';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');

function registration() {
  const scripts = [], actors = [];
  const names = load('components/Juggler.js', {
    Services: { scriptloader: { loadSubScript() {} }, ppmm: { loadProcessScript: (url, delayed) => scripts.push({ url, delayed }) } },
    ChromeUtils: {
      importESModule: () => ({ ActorManagerParent: { addJSWindowActors: a => actors.push(a) }, Helper: class {} }),
      generateQI: () => null,
    },
    Components: { classes: {}, interfaces: {}, ID: x => x },
  }, ['registerFrameActors']);
  return { scripts, actors, drive: names.registerFrameActors };
}

function run(script, processType) {
  const imported = [];
  vm.runInNewContext(decodeURIComponent(script.url.slice('data:,'.length)), {
    Services: { appinfo: { processType, PROCESS_TYPE_CONTENT: 2 } },
    ChromeUtils: { importESModule: url => imported.push(url) },
  });
  return imported;
}

test('one process script, for the processes born later and the ones already alive, at the registration of the frame actors', () => {
  const { scripts, drive } = registration();
  assert.equal(scripts.length, 0);
  drive();
  assert.equal(scripts.length, 1);
  assert.equal(scripts[0].delayed, true);
  assert.ok(scripts[0].url.startsWith('data:,'));
});

test('a content process loads the module of the actor at birth, the parent loads nothing', () => {
  const { scripts, actors, drive } = registration();
  drive();
  assert.equal(scripts.length, 1, 'no process script is registered: the modules of the actor wait for the first document');
  const child = actors[0].JugglerFrame.child.esModuleURI;
  assert.deepEqual(run(scripts[0], 2), [child]);
  assert.deepEqual(run(scripts[0], 0), []);
});

test('that module brings in the rest of the content side', () => {
  const read = file => fs.readFileSync(path.join(ROOT, file), 'utf8');
  assert.match(read('content/JugglerFrameChild.sys.mjs'), /^const \{ initialize \} = ChromeUtils\.importESModule\('resource:\/\/gre\/modules\/juggler\/content\/main\.js'\);/m);
  for (const module of ['FrameTree', 'PageAgent'])
    assert.match(read('content/main.js'), new RegExp(`^const \\{${module}\\} = ChromeUtils\\.importESModule\\(`, 'm'));
});
