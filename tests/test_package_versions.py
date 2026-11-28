import tempfile
import unittest
from pathlib import Path
from tools.ci.verify_package_versions import validate_sources, validate_configured


class PackageVersionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.header = self.root / "apps/studio-desktop/include/mrs/version.hpp"
        self.header.parent.mkdir(parents=True)
        self.header.write_text('inline constexpr std::string_view application_version = "0.14.1-fix3";\n'
                               'inline constexpr std::string_view live_application_version = "0.9.4";\n')
        self.juce = self.root / "cmake/Juce.cmake"
        self.juce.parent.mkdir()
        self.juce.write_text('juce_add_gui_app(MoonRiverStudioJuce VERSION ${PROJECT_VERSION} PRODUCT_NAME "Studio")\n'
                             'juce_add_gui_app(MRLiveJuce VERSION ${MRS_LIVE_BINARY_VERSION} PRODUCT_NAME "Live")\n')
        (self.root / "CMakeLists.txt").write_text('project(MoonRiverStudio VERSION "${MRS_STUDIO_BINARY_VERSION}" LANGUAGES C CXX)\n'
                                                  'set(MRS_LIVE_BINARY_VERSION "${CMAKE_MATCH_2}")\n')
        self.banner = "MR Studio 0.14.1-fix3 / MR Live 0.9.4 — Windows Release"
        self.workflow = self.root / ".github/workflows/audio-engine.yml"
        self.workflow.parent.mkdir(parents=True)
        self.workflow.write_text("run-name: " + self.banner + "\n", encoding="utf-8")

    def test_canonical(self):
        self.assertEqual(validate_sources(self.root, self.banner),
                         {"studio": "0.14.1", "live": "0.9.4"})

    def test_previous_failure(self):
        self.juce.write_text(self.juce.read_text().replace("${MRS_LIVE_BINARY_VERSION}", "0.9.3"))
        with self.assertRaisesRegex(ValueError, "MRLiveJuce"):
            validate_sources(self.root, self.banner)

    def test_banner_mismatch(self):
        with self.assertRaisesRegex(ValueError, "release banner"):
            validate_sources(self.root, self.banner.replace("0.9.4", "0.9.3"))

    def test_stale_run_name(self):
        self.workflow.write_text("run-name: " + self.banner.replace("0.9.4", "0.9.3"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "workflow run-name"):
            validate_sources(self.root, self.banner)

    def write_info(self, target, version):
        path = self.root / (target + "_artefacts") / "JuceLibraryCode" / "Info.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"VERSION\x1f{version}\x1eBUILD_VERSION\x1f{version}\x1e")

    def test_configured_resource(self):
        versions = validate_sources(self.root, self.banner)
        self.write_info("MoonRiverStudioJuce", "0.14.1")
        self.write_info("MRLiveJuce", "0.9.3")
        with self.assertRaisesRegex(ValueError, "MRLiveJuce"):
            validate_configured(self.root, versions, "studio-live")
        self.write_info("MRLiveJuce", "0.9.4")
        validate_configured(self.root, versions, "studio-live")
        validate_configured(self.root, versions, "studio")
