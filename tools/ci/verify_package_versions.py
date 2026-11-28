#!/usr/bin/env python3
"""Cheap source and JUCE resource-input checks for a Windows package."""
import argparse
import re
from pathlib import Path

VERSION = r"0\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?"
PRODUCTS = {
    "studio": ("application_version", "MoonRiverStudioJuce", "${PROJECT_VERSION}"),
    "live": ("live_application_version", "MRLiveJuce", "${MRS_LIVE_BINARY_VERSION}"),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate_sources(root, banner):
    header = (root / "apps/studio-desktop/include/mrs/version.hpp").read_text(encoding="utf-8")
    juce = (root / "cmake/Juce.cmake").read_text(encoding="utf-8")
    versions = {}
    for product, (symbol, target, variable) in PRODUCTS.items():
        matches = re.findall(r'(?m)^inline constexpr std::string_view ' + symbol
                             + r'\s*=\s*"(' + VERSION + r')";', header)
        require(len(matches) == 1, f"Missing/ambiguous {symbol}")
        version = matches[0]
        name = "MR Studio" if product == "studio" else "MR Live"
        labels = re.findall(name + r" (" + VERSION + r")(?![\w.-])", banner)
        require(labels == [version], f"{name}: release banner differs from {version}")
        declarations = re.findall(r"\bjuce_add_gui_app\(\s*" + target
                                  + r"\s+VERSION\s+(\S+)", juce)
        require(declarations == [variable], f"{target}: must derive VERSION from {variable}")
        versions[product] = version.split("-")[0]
    workflow = (root / ".github/workflows/audio-engine.yml").read_text(encoding="utf-8")
    run_names = [line for line in workflow.splitlines() if line.startswith("run-name:")]
    require(len(run_names) == 1, "Missing/ambiguous Release run-name")
    for name, product in (("MR Studio", "studio"), ("MR Live", "live")):
        labels = re.findall(name + r" (" + VERSION + r")(?![\w.-])", run_names[0])
        banner_version = re.search(name + r" (" + VERSION + r")", banner).group(1)
        require(labels and all(label == banner_version for label in labels),
                f"{name}: workflow run-name differs from release banner")
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    require('project(MoonRiverStudio VERSION "${MRS_STUDIO_BINARY_VERSION}"' in cmake,
            "Studio project must use canonical numeric version")
    require('set(MRS_LIVE_BINARY_VERSION "${CMAKE_MATCH_2}")' in cmake,
            "Missing canonical Live numeric version")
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
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("--banner", required=True)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--scope", default="studio-live")
    args = parser.parse_args()
    versions = validate_sources(args.root, args.banner)
    if args.build:
        validate_configured(args.build, versions, args.scope)
    print(f"Packaging {'configure' if args.build else 'source'} preflight PASS: {versions}")


if __name__ == "__main__":
    main()
