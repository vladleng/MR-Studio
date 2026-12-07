"""Run exact desktop CTest contracts within the existing Fast Core build."""
import argparse
import json
import os
import re
import subprocess

from affected_check_plan import CLIPS, WAV, report

OFFLINE = "desktop_offline_export"
EDIT = "desktop_clip_edits"


def required_desktop_checks(event_name, base, head):
    # The existing WAV regression stays mandatory in every Fast Core run.
    # No identifiable PR diff means we cannot rule out clip impact.
    if event_name != "pull_request":
        return (EDIT, OFFLINE)
    proposed = report(base, head)["checks"]
    if CLIPS in proposed or WAV in proposed:
        return (EDIT, OFFLINE)
    return (OFFLINE,)


def run_contracts(build_dir, test_names):
    ctest = ["ctest", "--test-dir", build_dir]
    catalog = json.loads(subprocess.check_output(
        [*ctest, "--show-only=json-v1"], text=True))
    for name in test_names:
        matches = [entry for entry in catalog["tests"] if entry["name"] == name]
        if len(matches) != 1 or any(
                p["name"] == "DISABLED" and p["value"]
                for p in matches[0].get("properties", [])):
            raise ValueError(f"Expected one enabled CTest named {name}")
    pattern = "^(" + "|".join(re.escape(name) for name in test_names) + ")$"
    print("Selected CTest contracts: " + ", ".join(test_names), flush=True)
    subprocess.run([*ctest, "--output-on-failure", "--no-tests=error", "-R", pattern],
                   check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True)
    args = parser.parse_args()
    base = os.environ.get("BASE_SHA", "")
    head = os.environ.get("HEAD_SHA", "")
    actual = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    if actual != head:
        raise SystemExit("Desktop contracts checkout SHA mismatch")
    run_contracts(args.build_dir, required_desktop_checks(
        os.environ.get("GITHUB_EVENT_NAME"), base, head))


if __name__ == "__main__":
    main()
