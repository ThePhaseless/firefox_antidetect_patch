"""prebuild check 13: the WebGPU sources never read the process environment on their own.

A read (`std::env::var`, `std::env::var_os`, `.with_env(`, `from_env(`, `getenv(`, `PR_GetEnv(`) in gfx/wgpu_bindings/src/*.rs or under
dom/webgpu of the head is red, except on a line that calls a Stealth-named function or carries a STEALTH-HOOK marker; a file of ours
(Stealth*, stealth_*), a comment, a string and a file elsewhere are not looked at. The two reads of the WebGPU server that were
Mozilla's (the instance flags, `WGPU_TRACE`) are shown in their old text (red, at the line) and in the text of the hooks (green).

    python -m pytest tools/tests/test_host_env_reads.py -q
"""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import prebuild as pb  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
SERVER = "gfx/wgpu_bindings/src/server.rs"
MARK = " // STEALTH-HOOK(fingerprint/webgpu/adapter-declaration)"

FLAGS_OLD = """    let mut instance_flags = (wgt::InstanceFlags::from_build_config()
        | wgt::InstanceFlags::AUTOMATIC_TIMESTAMP_NORMALIZATION
        | wgt::InstanceFlags::STRICT_WEBGPU_COMPLIANCE)
        .with_env();
"""
FLAGS_NEW = FLAGS_OLD.replace(".with_env();", ".stealth_with_env();" + MARK)
TRACE_OLD = """    if let Some(env_dir) = std::env::var_os("WGPU_TRACE") {
        match create_next_numbered_dir(&std::path::PathBuf::from(env_dir)) {
"""
TRACE_NEW = TRACE_OLD.replace('std::env::var_os("WGPU_TRACE")', 'stealth_webgpu_env::stealth_var_os("WGPU_TRACE")')


def server(*parts):
    return "fn a() {\n" + "".join(parts) + "    }\n}\n"


def found(text, path=SERVER, extra=None):
    files = {path: text, "dom/Other.cpp": "int o;\n"}
    files.update(extra or {})
    head = pb.MemTree(files)
    return pb.check_host_env_reads(pb.Project(pb.MemTree({"dom/Other.cpp": "int o;\n"}), head, series=REPO))


def test_the_old_text_of_the_two_server_reads_is_red_at_their_lines():
    f = found(server(FLAGS_OLD, TRACE_OLD))
    assert [(x.check, x.level, x.where) for x in f] == [(13, pb.FAIL, SERVER + ":5"), (13, pb.FAIL, SERVER + ":6")]
    assert ".with_env();" in f[0].what and "std::env::var_os" in f[1].what
    assert all("reads the process environment" in x.what and x.failure.rule == "product-01-no-value-from-the-host" for x in f)


def test_the_text_of_the_two_hooks_is_green():
    assert found(server(FLAGS_NEW, TRACE_NEW)) == []


def test_each_old_read_alone_is_red_and_each_new_one_alone_is_green():
    assert len(found(server(FLAGS_OLD, TRACE_NEW))) == 1
    assert len(found(server(FLAGS_NEW, TRACE_OLD))) == 1


@pytest.mark.parametrize("line", [
    'let v = std::env::var("X");', 'let v = std::env::var_os("X");', "let f = flags.with_env();", "let f = InstanceFlags::from_env();",
    'const char* v = getenv("X");', 'const char* v = PR_GetEnv("X");', 'let v = env::var("X");',
])
def test_each_listed_read_is_red(line):
    assert len(found(server("    " + line + "\n"))) == 1


def test_a_line_with_a_stealth_call_or_a_marker_is_green_and_a_neighbour_is_still_red():
    assert found(server('    let v = stealth_webgpu_env::stealth_var_os("X");\n')) == []
    assert found(server('    let v = std::env::var_os("X");' + MARK + "\n")) == []
    assert len(found(server('    let v = stealth_ok(1);\n    let w = std::env::var_os("X");\n'))) == 1


def test_a_comment_a_string_and_a_word_that_only_ends_like_a_read_are_not_reads():
    assert found(server('    // std::env::var_os("X")\n    /* flags.with_env() */\n    log("std::env::var(X)");\n    let a = my_from_env(1);\n')) == []


def test_the_scope_is_the_wgpu_bindings_folder_and_dom_webgpu_and_never_a_file_of_ours():
    read = server('    let v = std::env::var_os("X");\n')
    assert len(found(read, "gfx/wgpu_bindings/src/lib.rs")) == 1
    assert len(found(read, "dom/webgpu/ipc/WebGPUParent.rs")) == 1
    assert len(found('const char* v = getenv("X");\n', "dom/webgpu/Instance.cpp")) == 1
    assert found(read, "gfx/wgpu_bindings/src/stealth_webgpu_env.rs") == []
    assert found('const char* v = getenv("X");\n', "dom/webgpu/StealthWebGPUDeclaration.cpp") == []
    assert found(read, "gfx/wgpu_bindings/src/sub/deep.rs") == []              # only the files directly in gfx/wgpu_bindings/src
    assert found(read, "gfx/other/src/lib.rs") == []
    assert found(read, "dom/webgpu/readme.txt") == []
