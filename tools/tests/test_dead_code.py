"""dead_code: a function, a message or a flag of ours that nothing runs is red; what is used, a seam a test uses, and what text cannot decide
are not."""
import dead_code

FOLDER = "fingerprint/x/y"


def series(tmp_path, files):
    for name, text in files.items():
        path = tmp_path / FOLDER / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    return [str(f) for f in dead_code.problems(tmp_path, [FOLDER])]


def test_a_function_only_a_test_calls_is_red(tmp_path):
    found = series(tmp_path, {"src/dom/StealthX.cpp": "bool StealthOnlyTested() {\n  return true;\n}\n",
                              "src/dom/gtest/TestStealthX.cpp": "TEST(StealthX, a) { EXPECT_TRUE(StealthOnlyTested()); }\n"})
    assert len(found) == 1 and "StealthOnlyTested" in found[0] and "StealthX.cpp:1" in found[0]


def test_a_call_from_a_hook_from_our_file_or_from_javascript_is_a_use(tmp_path):
    assert series(tmp_path, {
        "src/dom/StealthX.cpp": "bool StealthHooked(int a) {\n  return a;\n}\nbool StealthWrapped() {\n  return true;\n}\n"
                                "void Window::StealthFromScript() {}\nbool F() {\n  return true &&\n      StealthWrapped();\n}\n",
        "src/juggler/x.js": "context.stealthFromScript();\n",
        "hooks.patch": "+++ b/dom/a.cpp\n+  Take(1, StealthHooked(2));\n"}) == []


def test_a_seam_says_so_in_its_name_and_a_test_uses_it(tmp_path):
    test = {"src/dom/gtest/TestStealthX.cpp": "TEST(StealthX, a) { StealthResetForTests(); }\n"}
    assert series(tmp_path, dict(test, **{"src/dom/StealthX.cpp": "void StealthResetForTests() {}\n"})) == []
    found = series(tmp_path, {"src/dom/StealthX.cpp": "void StealthResetForTests() {}\nvoid StealthOtherForTests() {}\n"})
    assert len(found) == 1 and "StealthOtherForTests" in found[0] and "no test uses it" in found[0]


def test_an_ipdl_message_nobody_sends_is_red(tmp_path):
    patch = "+++ b/ipc/PX.ipdl\n+  async StealthAsk(uint32_t a);\n+  async StealthTell(uint32_t a);\n"
    found = series(tmp_path, {"hooks.patch": patch, "src/ipc/StealthX.cpp": "void F() {\n  actor->SendStealthTell(1);\n}\n"})
    assert len(found) == 1 and "StealthAsk" in found[0]


def test_a_member_that_is_only_declared_is_red(tmp_path):
    found = series(tmp_path, {"src/dom/StealthX.h": "struct X {\n  int mStealthUnread = 0;\n  int mStealthRead = 0;\n};\n",
                              "src/dom/StealthX.cpp": "int F(X& x) {\n  return x.mStealthRead;\n}\n"})
    assert len(found) == 1 and "mStealthUnread" in found[0]


def test_a_flag_that_is_never_written_with_the_other_value_is_red(tmp_path):
    found = series(tmp_path, {"src/dom/StealthX.cpp": "static bool sOff = false;\nbool F() {\n  return sOff;\n}\n"})
    assert len(found) == 1 and "`sOff` is always false" in found[0]


def test_a_flag_that_is_written_or_that_text_cannot_decide_is_not_red(tmp_path):
    assert series(tmp_path, {"src/dom/StealthX.cpp":
                             "static bool sSet = false;\nvoid F() {\n  sSet = true;\n}\n"
                             "struct Held {\n  int a;\n  bool mOut = false;\n};\nvoid G(bool aOut) {\n  Held one = Held{1, aOut};\n}\n"
                             "struct Road {\n  bool mNone = false;\n};\nauto kField = &Road::mNone;\n"
                             "inline bool& Flag() {\n  static thread_local bool sDropped = false;\n  return sDropped;\n}\n"}) == []
