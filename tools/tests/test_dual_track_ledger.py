# SPDX-License-Identifier: MIT
"""M9 and R1 through the Git-backed metrics CLI."""
import json
from test_arch_metrics import MetricsRepo


class DualTrackTest(MetricsRepo):
    def setUp(self):
        super().setUp()
        self.row = self.track(1)
        self.commit("existing compatibility path")
        self.ledger(self.row)

    def reject(self):
        self.assertIn("ERROR R1 ", self.cli("--diff", "HEAD", expected=1))

    def test_initial_inventory(self):
        self.cli("--diff", "HEAD")
        self.assertEqual(json.loads(self.cli())["M9"], 1)
        self.ledger(self.row, self.track(2))
        self.reject()

    def test_growth_and_substitution(self):
        other = self.track(2)
        self.commit("baseline")
        self.ledger(self.row, other)
        self.reject()
        self.ledger(other)
        self.reject()

    def test_unregistered(self):
        self.commit("baseline")
        self.track(2)
        self.reject()

    def test_copied_marker_without_legacy_prefix(self):
        self.write("core/old1.c", "void old_bridge(void) {}")
        self.ledger(dict(self.row, markers={"core/old1.c": "old_bridge"}))
        self.commit("baseline")
        self.write("core/another.c", "void old_bridge(void) {}")
        self.reject()

    def test_retire_with_code(self):
        self.commit("baseline")
        (self.root / "tools/3_0_dual_track_ledger.json").unlink()
        self.reject()
        self.ledger()
        self.reject()
        (self.root / "core/old1.c").unlink()
        self.cli("--diff", "HEAD")

    def test_stale(self):
        self.commit("baseline")
        self.write("core/old1.c", "// legacy_1")
        self.reject()
        (self.root / "core/old1.c").unlink()
        self.reject()

    def test_schema(self):
        self.commit("baseline")
        for key in ("remove_when", "owner_issue"):
            with self.subTest(key=key):
                self.ledger({k: v for k, v in self.row.items() if k != key})
                self.reject()
        for change in (dict(owner_issue=True), dict(remove_when=" "), dict(status="done"),
                       dict(markers={}), dict(count=0)):
            self.ledger(dict(self.row, **change))
            self.reject()
        self.ledger(self.row, self.row)
        self.reject()
