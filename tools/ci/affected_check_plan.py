"""Explain proposed CI checks for a PR. Advisory only; never emits gate inputs."""
import argparse
import json
import os
import re
import subprocess
from collections import defaultdict

CORE = "Fast Core contracts"
GUI = "Windows JUCE GUI compile"
HOST = "Native MIDI/VST3 host contracts"
PACK = "Packaging source preflight (before a candidate)"
PACKAGE_CONTRACTS = "Packaging contracts"
DESIGN = "MR Design Lab validation"
CLIPS = "CTest: desktop_clip_edits"
WAV = "CTest: desktop_offline_export"
BROWSER = "CTest: juce_library_browser"
CONTRACTS = "Windows transcription contracts"
RUNTIME = "MuScriptor Windows runtime contract"
SEPARATION = "Separation CPU contracts"
MP3 = "Windows MP3 export contract"
FULL = {CORE, GUI, HOST, PACK, PACKAGE_CONTRACTS, DESIGN, CLIPS, WAV, BROWSER,
        CONTRACTS, RUNTIME, SEPARATION, MP3}

DESKTOP = "apps/studio-desktop/"
JUCE = "apps/studio-juce/src/"
VERSION_HEADER = DESKTOP + "include/mrs/version.hpp"
BROWSER_UI = {JUCE + name for name in (
    "LibraryBrowserView.cpp", "LibraryBrowserView.h", "LibraryBrowserSmoke.cpp",
)}
CLIP_WAV = {DESKTOP + path for path in (
    "include/mrs/clip_render_plan.hpp", "src/clip_edits.cpp", "src/clip_stretch.cpp",
)} | {"tests/desktop_tests.cpp"}
MP3_FILES = {"core/audio/src/mp3_windows.cpp", "core/audio/src/wav_resample.cpp",
             "core/audio/include/mrs/wav_resample.hpp", "tests/mp3_export_tests.cpp"}
# Both workflows also share resources and runtime setup; use a union for these inputs.
SEPARATION_FILES = {JUCE + name for name in (
    "SeparationModels.cpp", "SeparationModels.h",
)} | {DESKTOP + "src/separation_assets.cpp", "core/src/separation.cpp",
      "tests/separation_assets_tests.cpp", "tools/separation_check.cpp",
      "tools/separation_project_check.cpp"}
TRANSCRIPTION_FILES = {DESKTOP + path for path in (
    "include/mrs/audio_to_midi_worker.hpp", "src/audio_to_midi_worker.cpp",
)} | {"tools/transcription_runtime_check.cpp", "core/src/audio_to_midi.cpp",
      "core/src/ace_midi_protocol.cpp", "tests/audio_to_midi_worker_tests.cpp",
      "tests/python_transcription_tests.cpp", "tests/python_midi_fake.py"}
VERSION_VALUES = re.compile(
    rb'(?m)^(inline constexpr std::string_view (?:live_)?application_version = )'
    rb'"[0-9]+\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?";$'
)


def git(*args):
    return subprocess.check_output(["git", *args], stderr=subprocess.PIPE, timeout=30)


def diff(base, head):
    for sha in (base, head):
        if not re.fullmatch(r"[a-f0-9]{40}", sha):
            raise ValueError("Both inputs must be full commit SHAs")
        if git("cat-file", "-t", sha).strip() != b"commit":
            raise ValueError("Both inputs must be commits")
    ancestors = git("merge-base", "--all", base, head).decode("ascii").split()
    if len(ancestors) != 1:
        raise ValueError("Expected one unambiguous merge base")
    ancestor = ancestors[0]
    # NUL delimiters keep whitespace in paths intact. With rename detection off,
    # a rename includes a deletion and therefore takes the conservative route.
    raw = git("diff", "--raw", "--no-renames", "--no-ext-diff", "-z", ancestor, head, "--")
    records = raw.split(b"\0")
    if records.pop() != b"" or len(records) % 2:
        raise ValueError("Malformed Git diff")
    changes = []
    for meta, raw_path in zip(records[::2], records[1::2]):
        old_mode, new_mode, _, _, status = meta.decode("ascii").split()
        path = raw_path.decode("utf-8")
        regular = (old_mode, new_mode) in {(":100644", "100644"), (":000000", "100644")}
        if not regular or status not in {"A", "M"}:
            changes.append((path, "structural"))
        elif path == VERSION_HEADER and status == "M":
            old, new = (git("show", sha + ":" + path) for sha in (ancestor, head))
            old_masked, count_old = VERSION_VALUES.subn(rb'\1"<version>";', old)
            new_masked, count_new = VERSION_VALUES.subn(rb'\1"<version>";', new)
            changes.append((path, "version" if count_old == count_new == 2
                            and old != new and old_masked == new_masked else "unverified version"))
        else:
            changes.append((path, "regular"))
    return ancestor, changes


def classify(path, kind):
    if kind == "version":
        return "Only application version values changed", {CORE, PACK, PACKAGE_CONTRACTS}
    if kind != "regular":
        return "Deletion, rename, mode change or unverified version edit", FULL
    if path in BROWSER_UI:
        return "Isolated Library Browser UI", {CORE, GUI, BROWSER, PACK}
    if path in CLIP_WAV:
        return "Desktop clip editing / WAV render or its test suite", {CORE, GUI, CLIPS, WAV, PACK}
    if path in MP3_FILES:
        return "MP3 encoder / resampling", {CORE, MP3, PACK}
    if (path in SEPARATION_FILES
            or path.startswith(("tools/separation/", JUCE + "SeparationRunner", JUCE + "SeparationProject"))):
        return "Separation and shared transcription setup", {CORE, GUI, SEPARATION, CONTRACTS, RUNTIME, PACK}
    if (path in TRANSCRIPTION_FILES or path.startswith(("tools/transcription/", JUCE + "TranscriptionRuntime"))
            or path.startswith(DESKTOP) and "transcription" in path.rsplit("/", 1)[-1]):
        return "Transcription and its runtime", {CORE, GUI, CONTRACTS, RUNTIME, PACK}
    if (path.startswith("assets/ui/mr-uds/svg/") and path.endswith(".svg")
            or path.startswith(("assets/ui/mr-uds/layouts/", "assets/ui/mr-uds/tokens/"))
            and path.endswith(".json")):
        return "Design assets also consumed by native UI", {DESIGN, GUI, PACK}
    if path == JUCE + "LiveWindowLayout.h":
        return "Isolated Live window layout", {CORE, GUI, PACK}
    if path.startswith("core/"):
        return "Shared Core can affect Studio and Live", FULL
    if path.startswith((".github/", "tools/ci/", "cmake/", "sdk/", "third_party/")) or path == "CMakeLists.txt":
        return "CI, SDK, dependencies or build configuration", FULL
    return "Impact not mapped yet", FULL


def plan(changes, full_reason=None):
    checks = defaultdict(set)
    if full_reason or not changes:
        for check in FULL:
            checks[check].add(full_reason or "Empty diff: no narrowed recommendation")
    for path, kind in changes:
        reason, required = classify(path, kind)
        for check in required:
            checks[check].add(reason + ": " + path)
    return {check: sorted(reasons) for check, reasons in sorted(checks.items())}


def report(base, head):
    try:
        ancestor, changes = diff(base, head)
    except (ValueError, UnicodeError, OSError, subprocess.SubprocessError) as error:
        return {"mode": "advisory", "base": base, "head": head, "merge_base": None,
                "checks": plan([], "Git diff unavailable (" + type(error).__name__ + "); use full checks")}
    return {"mode": "advisory", "base": base, "head": head, "merge_base": ancestor,
            "checks": plan(changes)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True)
    parser.add_argument("--head", required=True)
    args = parser.parse_args()
    result = report(args.base, args.head)
    print(json.dumps(result, indent=2))
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            summary.write("## Proposed checks (advisory only)\n\n")
            summary.write("This report does not dispatch, skip, or approve any check.\n\n")
            summary.write(f"Changed-file merge base: `{result['merge_base']}`\n\n")
            for check, reasons in result["checks"].items():
                summary.write(f"- **{check}**\n")
                for reason in reasons[:5]:
                    safe = json.dumps(reason, ensure_ascii=True).replace("`", r"\u0060")
                    summary.write(f"  - `{safe}`\n")
                if len(reasons) > 5:
                    summary.write(f"  - {len(reasons) - 5} additional reasons in the job log\n")


if __name__ == "__main__":
    main()
