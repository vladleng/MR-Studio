import json
from pathlib import Path
import unittest
from unittest.mock import patch

import affected_check_plan as plan
import run_desktop_contracts as desktop


class DesktopContractTests(unittest.TestCase):
    def test_selects_both_when_clip_or_wav_is_affected(self):
        for checks in ({plan.CLIPS: []}, {plan.WAV: []}, dict.fromkeys(plan.FULL)):
            with self.subTest(checks=checks), patch.object(desktop, "report", return_value={"checks": checks}):
                self.assertEqual(desktop.required_desktop_checks("pull_request", "a", "b"),
                                 (desktop.EDIT, desktop.OFFLINE))

    def test_unrelated_pr_keeps_existing_wav_suite(self):
        with patch.object(desktop, "report", return_value={"checks": {plan.GUI: []}}):
            self.assertEqual(desktop.required_desktop_checks("pull_request", "a", "b"),
                             (desktop.OFFLINE,))

    def test_unavailable_diff_and_other_events_keep_both(self):
        for event in ("pull_request", "push", "workflow_dispatch"):
            self.assertEqual(desktop.required_desktop_checks(event, "", ""),
                             (desktop.EDIT, desktop.OFFLINE))

    @patch.object(desktop.subprocess, "run")
    @patch.object(desktop.subprocess, "check_output")
    def test_checks_registration_and_runs_exact_names_once(self, catalog, execute):
        catalog.return_value = json.dumps({"tests": [{"name": desktop.EDIT}, {"name": desktop.OFFLINE}]})
        desktop.run_contracts("build/core", (desktop.EDIT, desktop.OFFLINE))
        execute.assert_called_once_with(
            ["ctest", "--test-dir", "build/core", "--output-on-failure", "--no-tests=error",
             "-R", "^(desktop_clip_edits|desktop_offline_export)$"], check=True)

    @patch.object(desktop.subprocess, "run")
    @patch.object(desktop.subprocess, "check_output")
    def test_missing_duplicate_or_disabled_suite_fails(self, catalog, execute):
        good = {"name": desktop.OFFLINE}
        for tests in ([], [good, good], [{**good, "properties": [{"name": "DISABLED", "value": True}]}]):
            with self.subTest(tests=tests):
                catalog.return_value = json.dumps({"tests": tests})
                with self.assertRaisesRegex(ValueError, "one enabled CTest"):
                    desktop.run_contracts("build/core", (desktop.OFFLINE,))
        execute.assert_not_called()


class WorkflowWiringTests(unittest.TestCase):
    def test_core_does_not_duplicate_wav_and_checks_before_evidence(self):
        core = Path(".github/workflows/core-contracts.yml").read_text()
        self.assertNotIn("|desktop_offline_export|", core)
        self.assertLess(core.index("run_desktop_contracts.py"), core.index("ci_evidence.py core-contracts"))

    def test_gui_only_never_uploads_or_records_admission_evidence(self):
        gui = Path(".github/workflows/windows-juce-gui-compile.yml").read_text()
        call, other = gui.split("  pull_request:", 1)
        self.assertIn("gui_only_advisory:", call)
        self.assertNotIn("gui_only_advisory:", other)
        self.assertIn("!inputs.gui_only_advisory && (", gui.split("  midi-host:", 1)[1].split("    name:", 1)[0])
        self.assertIn("!inputs.gui_only_advisory && (", gui.split("  live-runtime:", 1)[1].split("    name:", 1)[0])
        self.assertIn("Resolve explicit diagnostic EXE request\n        if: ${{ !inputs.gui_only_advisory }}", gui)
        for step in ("Record successful source and profile evidence", "Upload check evidence"):
            self.assertIn("- name: " + step + "\n        if: ${{ !inputs.gui_only_advisory }}", gui)


if __name__ == "__main__":
    unittest.main()
