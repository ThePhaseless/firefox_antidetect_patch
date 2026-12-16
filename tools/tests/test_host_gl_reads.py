"""prebuild check 12: a GL parameter a page reads, declared or constant, is never read from the host.

`tools/host-reads.json` lists the pname macros (the four stencil masks first). Under dom/canvas and gfx/gl of the head, a getter (`GetUIntegerv`,
`GetIntegerv`, `fGetIntegerv`, `GetIntAs<...>`, `GetBooleanv`, `GetFloatv`, on any receiver or none) called with a listed pname is red, whatever
its receiver; a callee named Stealth... (ours: it returns the declared or constant value) is green, so is a pname the file does not list and
text in a comment.

    python -m pytest tools/tests/test_host_gl_reads.py -q
"""
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import prebuild as pb  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
ROWS = pb.load_host_reads(REPO)
FILE = "dom/canvas/WebGLContextValidate.cpp"
MASKS = ["LOCAL_GL_STENCIL_VALUE_MASK", "LOCAL_GL_STENCIL_BACK_VALUE_MASK", "LOCAL_GL_STENCIL_WRITEMASK", "LOCAL_GL_STENCIL_BACK_WRITEMASK"]


def body(stmt):
    return "void WebGLContext::Init() {\n  GLuint m = 0;\n  %s\n}\n" % stmt


def project(text, path=FILE):
    head = {path: text, "dom/Other.cpp": "int o;\n"}
    return pb.Project(pb.MemTree({"dom/Other.cpp": "int o;\n"}), pb.MemTree(head), series=REPO)


def found(text, path=FILE):
    return pb.check_host_gl_reads(project(text, path))


def test_the_four_stencil_masks_are_listed_with_a_why():
    assert [r["pname"] for r in ROWS] == MASKS
    assert all(len(r["why"]) >= 20 for r in ROWS)


def test_a_host_read_of_a_listed_pname_is_red_with_where_what_and_rule():
    f = found(body("gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);"))
    assert len(f) == 1 and f[0].check == 12 and f[0].level == pb.FAIL
    assert f[0].where == FILE + ":3"
    assert "gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);" in f[0].what and "read of the host; declare it at birth" in f[0].what
    assert f[0].failure.rule == "product-01-no-value-from-the-host"


def test_the_stealth_function_of_ours_is_green():
    assert found(body("StealthGetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);")) == []
    assert found(body("gl->StealthGetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);")) == []


def test_a_pname_that_is_not_listed_is_green():
    assert found(body("gl->GetUIntegerv(LOCAL_GL_MAX_TEXTURE_SIZE, &m);")) == []
    assert found(body("gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK_NOT_A_NAME, &m);")) == []


@pytest.mark.parametrize("pname", MASKS)
def test_each_listed_pname_is_red(pname):
    assert len(found(body("mGL->GetUIntegerv(%s, &m);" % pname))) == 1


@pytest.mark.parametrize("call", [
    "gl->GetUIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "gl->GetIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "gl->fGetIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "m = gl->GetIntAs<GLuint>(LOCAL_GL_STENCIL_VALUE_MASK);",
    "gl->GetBooleanv(LOCAL_GL_STENCIL_VALUE_MASK, &b);",
    "gl->GetFloatv(LOCAL_GL_STENCIL_VALUE_MASK, &f);",
    "mGL->fGetIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "gl.GetUIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "GetUIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "gl->GetUIntegerv(\n      LOCAL_GL_STENCIL_VALUE_MASK, &m);",
    "gl->GetUIntegerv(GL_STENCIL_VALUE_MASK, &m);",
])
def test_each_getter_variant_is_red(call):
    assert len(found(body(call))) == 1


def test_text_in_a_comment_or_a_string_is_not_a_call():
    text = body("// gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);\n  /* gl->GetIntegerv(LOCAL_GL_STENCIL_VALUE_MASK, &m); */\n"
                '  Log("gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m)");')
    assert found(text) == []


def test_a_case_label_and_a_non_getter_are_not_reads():
    assert found(body("switch (pname) { case LOCAL_GL_STENCIL_WRITEMASK: break; }\n  gl->fStencilMask(LOCAL_GL_STENCIL_WRITEMASK);")) == []


def test_only_dom_canvas_and_gfx_gl_are_scanned():
    call = body("gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);")
    assert len(found(call, "gfx/gl/GLContext.cpp")) == 1
    assert found(call, "dom/media/Other.cpp") == []
    assert found(call, "dom/canvas/notes.txt") == []


def test_the_line_of_a_multiline_call_is_the_line_of_its_pname():
    f = found(body("gl->GetUIntegerv(\n      LOCAL_GL_STENCIL_VALUE_MASK, &m);"))
    assert f[0].where == FILE + ":4"


def test_the_file_of_the_series_is_a_list_of_rows_and_a_bad_row_is_refused(tmp_path):
    (tmp_path / "tools").mkdir()
    (tmp_path / "tools" / "host-reads.json").write_text(json.dumps([{"pname": "stencil", "why": "x"}]), encoding="utf-8")
    with pytest.raises(SystemExit) as e:
        pb.load_host_reads(tmp_path)
    assert "product-01-no-value-from-the-host" in str(e.value)
