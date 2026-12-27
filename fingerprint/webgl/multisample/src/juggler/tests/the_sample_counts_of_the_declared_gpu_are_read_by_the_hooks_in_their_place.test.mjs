// The multisample counts of a renderbuffer are the ones of the declared GPU (StealthGLSampleCounts.cpp, run by the gtest suite of gfx/gl).
// Five lines of Mozilla's WebGL files carry it, each one the place where Mozilla reads or allocates a count:
//  - the guard at the top of GLContext::fGetInternalformativ: the list of SAMPLES and NUM_SAMPLE_COUNTS, from which the page reads
//    getInternalformatParameter and Mozilla takes the most a format does (FormatUsageInfo::ResolveMaxSamples);
//  - the guard at the top of FormatUsageInfo::MaxSamples: the most a format has, read from the declaration at every call, not from
//    the answer of the GL that Mozilla keeps per format and context;
//  - the guard at the top of WebGLRenderbuffer::GetRenderbufferParameter: RENDERBUFFER_SAMPLES;
//  - the wrap of the SAMPLES read with a framebuffer bound (WebGLContext::GetParameter);
//  - the rewire of the samples of the storage call, the count the host allocates (DoRenderbufferStorageMaybeMultisample), after the
//    switch that settles the format and before the error scope, so that the question put to the host is not an error of the storage.
// And one line that must stay as Mozilla wrote it: MAX_SAMPLES of WebGL2 (WebGL2ContextState.cpp), which a page reads from the
// declaration in the client, never from this line.
//
// Source guards: each test goes red when its line goes, moves out of its place, or Mozilla's own line beside it changes.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const TREE = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = rel => fs.readFileSync(path.join(TREE, rel), 'utf8');
const MARK = '// STEALTH-HOOK(fingerprint/webgl/multisample)';

// The text of a function from its signature to the closing brace at the column the signature has.
function body(text, signature, column = 0) {
  const from = text.indexOf(signature);
  assert.ok(from >= 0, signature);
  assert.equal(text.indexOf(signature, from + 1), -1, `${signature} twice`);
  const close = `\n${' '.repeat(column)}}\n`;
  return text.slice(from, text.indexOf(close, from) + close.length);
}

// The first statement of a function: what follows the line that opens its body.
function firstStatement(fn) {
  return fn.slice(fn.indexOf('{\n') + 2).split('\n')[0];
}

function includeAfterABlankLine(rel, includeLine) {
  const lines = read(rel).split('\n');
  const at = lines.indexOf(`${includeLine}  ${MARK}`);
  assert.ok(at > 0, `${rel}: the include of the hook`);
  assert.equal(lines[at - 1], '', `${rel}: a blank line before the include`);
  assert.equal(lines.filter(l => l.includes(includeLine)).length, 1, `${rel}: the include once`);
}

test('the list of sample counts of a renderbuffer format is answered by the guard at the top of fGetInternalformativ', () => {
  const fn = body(read('gfx/gl/GLContext.h'), '  void fGetInternalformativ(GLenum target, GLenum internalformat, GLenum pname,', 2);
  assert.equal(
    firstStatement(fn),
    `    if (StealthDeclaredInternalformativ(this, target, internalformat, pname, bufSize, params)) return;  ${MARK}`
  );
  assert.ok(fn.indexOf('StealthDeclaredInternalformativ') < fn.indexOf('BEFORE_GL_CALL'), 'the guard is before the call of the host');
  assert.ok(fn.includes('mSymbols.fGetInternalformativ(target, internalformat, pname, bufSize,'), "Mozilla's call stays");
  includeAfterABlankLine('gfx/gl/GLContext.h', '#include "StealthGLSampleCounts.h"');
});

test('RENDERBUFFER_SAMPLES is answered by the guard at the top of GetRenderbufferParameter', () => {
  const text = read('dom/canvas/WebGLRenderbuffer.cpp');
  const fn = body(text, 'GLint WebGLRenderbuffer::GetRenderbufferParameter(RBParam pname) const {');
  assert.equal(
    firstStatement(fn),
    `  if (GLint rv; StealthDeclaredRenderbufferSamples(pname.get(), mImageInfo.mSamples, &rv)) return rv;  ${MARK}`
  );
  assert.ok(fn.includes('gl->fGetRenderbufferParameteriv(LOCAL_GL_RENDERBUFFER, pname.get(), &i);'), "Mozilla's read stays");
  includeAfterABlankLine('dom/canvas/WebGLRenderbuffer.cpp', '#include "StealthGLSampleCounts.h"');
});

test('the count the host allocates is settled after the format is, and before the error scope and the storage call', () => {
  const fn = body(
    read('dom/canvas/WebGLRenderbuffer.cpp'),
    'static GLenum DoRenderbufferStorageMaybeMultisample(gl::GLContext* gl,'
  );
  const hook = `  samples = StealthPhysicalRenderbufferSamples(gl, internalFormat, samples);  ${MARK}\n`;
  assert.ok(fn.includes(hook), 'the rewire of the samples');
  assert.equal(fn.match(/StealthPhysicalRenderbufferSamples\(/g).length, 1);
  assert.ok(fn.indexOf(hook) > fn.indexOf('MOZ_CRASH("GFX: GL_DEPTH_STENCIL is not valid here.");'), 'after the switch of the format');
  assert.ok(
    fn.indexOf(hook) + hook.length === fn.indexOf('  gl::GLContext::LocalErrorScope errorScope(*gl);'),
    'right before the error scope: the question to the host is not an error of the storage'
  );
  assert.ok(fn.indexOf(hook) < fn.indexOf('gl->fRenderbufferStorageMultisample('), 'before the storage call');
  assert.ok(fn.includes('  if (samples > 0) {\n    gl->fRenderbufferStorageMultisample('), "Mozilla's branch on the samples stays");
});

test('SAMPLES with a framebuffer bound wraps the read of the host and keeps it inside', () => {
  const text = read('dom/canvas/WebGLContextState.cpp');
  const hook =
    `        return Some(StealthDeclaredFramebufferSamples(mBoundDrawFramebuffer->Attachments(), gl->GetIntAs<uint32_t>(LOCAL_GL_SAMPLES)));  ${MARK}\n`;
  assert.equal(text.split(hook).length - 1, 1, 'the wrap, once');
  assert.ok(text.includes('        DoBindFB(fb, LOCAL_GL_FRAMEBUFFER);\n' + hook), "after Mozilla's bind of the framebuffer");
  assert.ok(text.includes('gl->GetIntAs<uint32_t>(LOCAL_GL_SAMPLES)'), "Mozilla's expression is inside the wrap");
  assert.ok(!text.includes('        return Some(gl->GetIntAs<uint32_t>(LOCAL_GL_SAMPLES));'), 'the unwrapped line is gone');
  includeAfterABlankLine('dom/canvas/WebGLContextState.cpp', '#include "StealthGLSampleCounts.h"');
});

test('the most samples a format has is asked first of the declaration, by the guard at the top of MaxSamples', () => {
  const text = read('dom/canvas/WebGLFormats.h');
  const fn = body(text, '  uint32_t MaxSamples(gl::GLContext& gl) const {', 2);
  assert.equal(
    firstStatement(fn),
    `    if (const auto declared = StealthDeclaredMaxSamples(maxSamplesKnown, format->sizedFormat)) return *declared;  ${MARK}`
  );
  assert.ok(fn.includes('      ResolveMaxSamples(gl);'), "Mozilla's resolve stays");
  assert.ok(
    text.includes(
      '    if (format->IsColorFormat() && format->baseType != TextureBaseType::Float) {\n      maxSamplesKnown = true;\n    }'
    ),
    "Mozilla's constructor, which fixes the integer color formats at 0, is as it was: nothing of its condition is copied"
  );
  includeAfterABlankLine('dom/canvas/WebGLFormats.h', '#include "StealthGLSampleCounts.h"');
});

test('MAX_SAMPLES of WebGL2 stays as Mozilla wrote it: a page reads it from the declaration, in the client', () => {
  const text = read('dom/canvas/WebGL2ContextState.cpp');
  assert.ok(!text.includes('STEALTH-HOOK(fingerprint/webgl/multisample)'), 'no hook of the sample counts');
  assert.ok(text.includes('    case LOCAL_GL_MAX_SAMPLES:'), "Mozilla's case");
  const client = read('dom/canvas/ClientWebGLContext.cpp');
  assert.ok(
    client.includes('const StealthWebGLParameterAnswer stealthAnswer(*this, cx, pname, retval, rv);'),
    'getParameter answers from the declaration on the way out of the client'
  );
});

test('the build files name our files, on the lines of the multisample folder', () => {
  assert.ok(
    read('gfx/gl/moz.build').includes(
      `UNIFIED_SOURCES += ["StealthGLMultisample.cpp", "StealthGLSampleCounts.cpp"]  # STEALTH-HOOK(fingerprint/webgl/multisample)\n`
    )
  );
  assert.ok(
    read('gfx/gl/gtest/moz.build').includes(
      `UNIFIED_SOURCES += ["TestStealthGLMultisample.cpp", "TestStealthGLSampleCounts.cpp"]  # STEALTH-HOOK(fingerprint/webgl/multisample)\n`
    )
  );
  assert.ok(
    read('gfx/gl/moz.build').includes(
      `    "SurfaceTypes.h",\n]\nEXPORTS += ["StealthGLSampleCounts.h"]  # STEALTH-HOOK(fingerprint/webgl/multisample)\n`
    ),
    'the header is exported: GLContext.h, which every includer of the GL takes from the exported headers, includes it'
  );
  assert.ok(fs.existsSync(path.join(TREE, 'gfx/gl/StealthGLSampleCounts.h')));
  assert.ok(fs.existsSync(path.join(TREE, 'gfx/gl/StealthGLSampleCounts.cpp')));
  assert.ok(fs.existsSync(path.join(TREE, 'gfx/gl/gtest/TestStealthGLSampleCounts.cpp')));
});
