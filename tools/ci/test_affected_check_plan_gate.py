import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import affected_check_plan as ci


class AffectedCheckPlanTests(unittest.TestCase):
    def test_scoped_components_are_unioned(self):
        plan = ci.plan([(path, "regular") for path in (
            "apps/studio-juce/src/LibraryBrowserView.cpp",
            "apps/studio-desktop/include/mrs/clip_render_plan.hpp",
            "tests/desktop_tests.cpp",
        )])
        self.assertEqual(set(plan), {ci.CORE, ci.GUI, ci.BROWSER, ci.CLIPS, ci.WAV, ci.PACK})
        self.assertEqual(len(plan[ci.CLIPS]), 2)

    def test_native_design_assets_and_live_ui(self):
        self.assertEqual(set(ci.plan([("assets/ui/mr-uds/svg/track.svg", "regular")])),
                         {ci.DESIGN, ci.GUI, ci.PACK})
        self.assertEqual(set(ci.plan([(ci.JUCE + "LiveWindowLayout.h", "regular")])),
                         {ci.CORE, ci.GUI, ci.PACK})

    def test_specialized_dependencies(self):
        routes = {
            "tools/separation/requirements-cpu.txt":
                {ci.CORE, ci.GUI, ci.SEPARATION, ci.CONTRACTS, ci.RUNTIME, ci.PACK},
            "tools/transcription/check.py": {ci.CORE, ci.GUI, ci.CONTRACTS, ci.RUNTIME, ci.PACK},
            "core/audio/src/mp3_windows.cpp": {ci.CORE, ci.MP3, ci.PACK},
        }
        for path, expected in routes.items():
            with self.subTest(path=path):
                self.assertEqual(set(ci.plan([(path, "regular")])), expected)

    def test_higher_risk_and_unclassified_inputs_expand_any_narrow_plan(self):
        for path in ("a NEW FILE", "CMakeLists.txt", "core/audio/src/engine.cpp",
                     "tools/ci/Package-Windows.ps1", ".github/workflows/audio-engine.yml"):
            with self.subTest(path=path):
                recommendation = ci.plan([("tests/desktop_tests.cpp", "regular"), (path, "regular")])
                self.assertEqual(set(recommendation), ci.FULL)
                self.assertTrue(any(path in reason for reason in recommendation[ci.HOST]))

    def test_empty_or_unavailable_diff_is_full(self):
        self.assertEqual(set(ci.plan([])), ci.FULL)
        invalid = ci.report("main", "HEAD")
        self.assertIsNone(invalid["merge_base"])
        self.assertEqual(set(invalid["checks"]), ci.FULL)


class GitDiffPlanTests(unittest.TestCase):
    def setUp(self):
        previous = Path.cwd()
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        os.chdir(temp.name)
        self.addCleanup(os.chdir, previous)
        self.git("init", "--initial-branch=main")
        self.git("config", "user.email", "ci-test@example.invalid")
        self.git("config", "user.name", "CI fixture")
        self.git("config", "commit.gpgsign", "false")
        self.git("config", "core.autocrlf", "false")
        self.path = ci.JUCE + "LibraryBrowserView.cpp"
        self.header = Path(ci.VERSION_HEADER)
        self.version = ('inline constexpr std::string_view application_version = "0.19.1";\n'
                        'inline constexpr std::string_view live_application_version = "0.9.9-Upd1";\n')
        self.write(self.path, "old UI")
        self.write(self.header, self.version)
        self.initial = self.commit()

    def git(self, *args):
        return subprocess.check_output(["git", *args], stderr=subprocess.PIPE, text=True).strip()

    def write(self, path, text):
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")

    def commit(self):
        self.git("add", "--all")
        self.git("commit", "-m", "CI fixture")
        return self.git("rev-parse", "HEAD")

    def test_three_dot_diff_ignores_base_only_changes(self):
        self.git("branch", "feature")
        self.write("core/audio/src/engine.cpp", "an unrelated base change")
        upstream = self.commit()
        self.git("switch", "feature")
        self.write(self.path, "new UI")
        result = ci.report(upstream, self.commit())
        self.assertEqual(result["merge_base"], self.initial)
        self.assertEqual(set(result["checks"]), {ci.CORE, ci.GUI, ci.BROWSER, ci.PACK})

    def test_rename_checks_both_old_and_new_paths(self):
        renamed = ci.JUCE + "LibraryBrowserView.h"
        self.git("mv", self.path, renamed)
        result = ci.report(self.initial, self.commit())
        self.assertEqual(set(result["checks"]), ci.FULL)
        self.assertTrue(any(self.path in reason for reason in result["checks"][ci.HOST]))

    def test_version_is_narrow_only_when_nothing_else_in_header_changes(self):
        self.write(self.header, self.version.replace("0.19.1", "0.19.1-Upd1"))
        version_only = self.commit()
        self.assertEqual(set(ci.report(self.initial, version_only)["checks"]),
                         {ci.CORE, ci.PACK, ci.PACKAGE_CONTRACTS})
        self.write(self.header, self.version + "int different_code;\n")
        self.assertEqual(set(ci.report(version_only, self.commit())["checks"]), ci.FULL)


if __name__ == "__main__":
    unittest.main()
