"""The marks of tools/tests.

`restates_churn`: the test says again, over the whole series, what check's churn rule (C18) says, so it is red for the same hunks as C18. The export
gate lets such a test through as a `TODO after export` line when check's own churn failure was tolerated and nothing else is red
(tools/export_gate.py restating_churn reads the mark from the syntax tree; docs/decisions/series-01-export-is-the-only-writer.md).
"""


def pytest_configure(config):
    config.addinivalue_line("markers", "restates_churn: the test says again over the whole series what check's C18 (no churn row) says; the export gate "
                                       "lets it through exactly when check's own C18 was tolerated")
