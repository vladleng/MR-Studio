#!/usr/bin/env python3
"""Cheap source and JUCE resource-input checks for a Windows package.

CLOUD keeps the strict contract: the release banner, the workflow run-name and
`version.hpp` must agree. LOCAL derives the banner from `version.hpp` and uses
`--local` so a stale cloud run-name does not block a local candidate.
"""
import argparse
import json
import re
from pathlib import Path

VERSION = r"0\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?"
PRODUCTS = {
    "studio": ("application_version", "MoonRiverStudioJuce", "${PROJECT_VERSION}"),
    "live": ("live_application_version", "MRLiveJuce", "${MRS_LIVE_BINARY_VERSION}"),
}
NAMES = {"studio": "MR Studio", "live": "MR Live"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_source_versions(root):
    """Return the full application versions declared in the canonical header."""
    header = (root / "apps/studio-desktop/include/mrs/version.hpp").read_text(encoding="utf-8")
    versions = {}
    for product, (symbol, _, _) in PRODUCTS.items():
        matches = re.findall(r'(?m)^inline constexpr std::string_view ' + symbol
                             + r'\s*=\s*"(' + VERSION + r')";', header)
        require(len(matches) == 1, f"Missing/ambiguous {symbol}")
        versions[product] = matches[0]
    return versions


def release_banner(versions):
    return f"MR Studio {versions['studio']} / MR Live {versions['live']} - Windows Release"


def validate_sources(root, banner, check_workflow=True):
    full = read_source_versions(root)
    juce = (root / "cmake/Juce.cmake").read_text(encoding="utf-8")
    versions = {}
    for product, (_, target, variable) in PRODUCTS.items():
        version = full[product]
        name = NAMES[product]
        labels = re.findall(name + r" (" + VERSION + r")(?![\w.-])", banner)
        require(labels == [version], f"{name}: release banner differs from {version}")
        declarations = re.findall(r"\bjuce_add_gui_app\(\s*" + target
                                  + r"\s+VERSION\s+(\S+)", juce)
        require(declarations == [variable], f"{target}: must derive VERSION from {variable}")
        versions[product] = version.split("-")[0]
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    require('project(MoonRiverStudio VERSION "${MRS_STUDIO_BINARY_VERSION}"' in cmake,
            "Studio project must use canonical numeric version")
    require('set(MRS_LIVE_BINARY_VERSION "${CMAKE_MATCH_2}")' in cmake,
            "Missing canonical Live numeric version")
    if check_workflow:
        workflow = (root / ".github/workflows/audio-engine.yml").read_text(encoding="utf-8")
        run_names = [line for line in workflow.splitlines() if line.startswith("run-name:")]
        require(len(run_names) == 1, "Missing/ambiguous Release run-name")
        for name, product in (("MR Studio", "studio"), ("MR Live", "live")):
            labels = re.findall(name + r" (" + VERSION + r")(?![\w.-])", run_names[0])
            banner_version = re.search(name + r" (" + VERSION + r")", banner).group(1)
            require(labels and all(label == banner_version for label in labels),
                    f"{name}: workflow run-name differs from release banner")
    return versions


def validate_configured(build, versions, scope):
    # JUCE 9.0.3 writes Info.txt at configure time and passes it verbatim
    # to juceaide rcfile at build time. Records use ASCII US/RS separators.
    for product, (_, target, _) in PRODUCTS.items():
        if product == "live" and scope in {"studio", "studio-ui", "separation", "separation-ui"}:
            continue
        info = build / (target + "_artefacts") / "JuceLibraryCode" / "Info.txt"
        records = info.read_text(encoding="utf-8").split("\x1e")
        expected = versions[product]
        for key in ("VERSION", "BUILD_VERSION"):
            actual = [record.split("\x1f", 1)[1] for record in records
                      if record.startswith(key + "\x1f")]
            require(actual == [expected], f"{target} {key}: {actual}, expected {expected}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("--banner")
    parser.add_argument("--build", type=Path)
    parser.add_argument("--scope", default="studio-live")
    parser.add_argument("--local", action="store_true",
                        help="LOCAL preflight: derive versions from version.hpp, do not require a matching run-name")
    parser.add_argument("--print-versions", action="store_true", help="print version.hpp versions as JSON")
    args = parser.parse_args()
    if args.print_versions:
        print(json.dumps(read_source_versions(args.root)))
        return
    if args.local and not args.banner:
        args.banner = release_banner(read_source_versions(args.root))
    if not args.banner:
        parser.error("--banner is required unless --local or --print-versions is used")
    versions = validate_sources(args.root, args.banner, check_workflow=not args.local)
    if args.build:
        validate_configured(args.build, versions, args.scope)
    print(f"Packaging {'configure' if args.build else 'source'} preflight PASS ({'LOCAL' if args.local else 'CLOUD'}): {versions}")


if __name__ == "__main__":
    main()
