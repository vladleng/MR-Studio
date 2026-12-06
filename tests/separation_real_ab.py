"""Offline real-weight A/B for #478; run with the managed Python runtime.

No downloads, private audio or runtime modification. The full-stem reference
uses the same pinned worker, with only the MDX redundant-pass shortcut disabled.
Each case runs execute() in a fresh process (Torch thread pools are process-local).
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import time

import numpy as np
import soundfile as sf

ROOT = Path(__file__).resolve().parents[1]
WORKER = ROOT / "tools/separation/worker.py"
PROFILES = json.loads(WORKER.with_name("mr_separation_profiles.json").read_text(encoding="utf-8"))
FT = "official-htdemucs-ft-4-v1"
MDX = "mdx-kara2-2-v1"
CHILD = r"""
import json, runpy, sys, time
from pathlib import Path
from unittest.mock import patch
worker_path, request_path, work_path, reference = sys.argv[1:]
worker = runpy.run_path(worker_path)
worker["block_network"]()
req = json.loads(Path(request_path).read_text(encoding="utf-8"))
work = Path(work_path)
events = []
def emit(phase, **fields):
    events.append(dict(phase=phase, **fields))
started = time.perf_counter()
execute = worker["execute"]
if reference == "mdx-reference":
    # Test-only override; production is never configured by a hidden flag.
    with patch.dict(execute.__globals__, {"can_skip_mdx_match_mix": lambda *_: False}):
        manifest = execute(req, work, emit, lambda: None)
else:
    manifest = execute(req, work, emit, lambda: None)
(work / "ab_metrics.json").write_text(json.dumps({"events": events,
    "worker_elapsed_seconds": time.perf_counter() - started,
    "manifest": manifest}, allow_nan=False), encoding="utf-8")
"""


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def fixture(path, duration=6):
    rate = 44100
    t = np.arange(rate * duration, dtype=np.float64) / rate
    envelope = np.exp(-9 * (t % 0.5))
    left = 0.18 * np.sin(2*np.pi*73*t) + 0.08*np.sin(2*np.pi*437*t) + 0.07*envelope*np.sin(2*np.pi*1800*t)
    right = 0.15 * np.sin(2*np.pi*73*t+0.2) + 0.06*np.sin(2*np.pi*551*t) + 0.05*envelope*np.sin(2*np.pi*1700*t)
    sf.write(str(path), np.stack((left, right), axis=1).astype(np.float32), rate, subtype="FLOAT")


def execute_case(root, profile, selection, model_root, source, threads, case_name, reference=False):
    work = root / case_name
    work.mkdir()
    frames = sf.info(str(source)).frames
    req = {"version": 1, "type": "submit", "job_id": case_name, "session_id": "selected-stem-ab",
           "source_revision": "synthetic-v1", "source_path": str(source),
           "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
           "source_start": "0", "source_frames": str(frames), "timeline_start": "123",
           "project_rate": "48000", "threads": str(threads), "memory_bytes": str(2 * 1024**3),
           "device": "cpu", "model_dir": str(model_root / profile["id"]),
           "model": profile["id"], "chunk": "small" if profile["id"] == FT else "default",
           "stems": selection}
    request_path = work / "request.json"
    request_path.write_text(json.dumps(req), encoding="utf-8")
    print(f"Real A/B {profile['id']}: {case_name} {selection}", flush=True)
    started = time.perf_counter()
    subprocess.run([sys.executable, "-I", "-B", "-c", CHILD, str(WORKER), str(request_path), str(work),
                    "mdx-reference" if reference and profile["id"] == MDX else "normal"],
                   cwd=work, check=True, timeout=600)
    wall = time.perf_counter() - started
    metrics = json.loads((work / "ab_metrics.json").read_text(encoding="utf-8"))
    manifest = metrics["manifest"]
    require(manifest["effective_device"] == "cpu", "unexpected inference device")
    require(manifest["selected_stems"] == selection, "selected manifest mismatch")
    require(manifest["configured_threads"] == threads, "thread mismatch")
    result_dir = work / "result"
    expected_files = {s.lower()+".wav" for s in selection} | {"manifest.json"}
    require({p.name for p in result_dir.iterdir()} == expected_files, "unexpected final output files")
    native = set(selection)
    if profile["id"] == "official-htdemucs-derived-2-v1" and "Instrumental" in native:
        native.remove("Instrumental")
        native.update(("Bass", "Drums", "Other"))
    if profile["id"] == "mel-roformer-kim-2-v1" and "Instrumental" in native:
        native.remove("Instrumental")
        native.add("Other")
    require({p.name for p in (work / "native").iterdir()} == {s.lower()+".wav" for s in native},
            "unexpected native output files")
    progress = [e for e in metrics["events"] if "current_pass" in e]
    expected_passes = len(selection) if profile["id"] == FT else (2 if reference and profile["id"] == MDX else 1)
    require(bool(progress), "no structured backend progress")
    require({int(e["passes"]) for e in progress} == {expected_passes}, "incorrect planned passes")
    require({int(e["current_pass"]) for e in progress} == set(range(1, expected_passes+1)), "incorrect executed passes")
    chunks = {}
    for index in range(1, expected_passes+1):
        p = [e for e in progress if int(e["current_pass"]) == index]
        require(p[0]["completed"] == "0" and p[-1]["completed"] == p[-1]["total"], "unfinished pass")
        require(all(e["total"] == p[0]["total"] for e in p), "unstable chunk count")
        require([int(e["completed"]) for e in p] == sorted(int(e["completed"]) for e in p), "regressing progress")
        chunks[str(index)] = int(p[-1]["total"])
    audio = {}
    for stem in selection:
        file = result_dir / (stem.lower()+".wav")
        data, sr = sf.read(str(file), dtype="float32", always_2d=True)
        require(sr == 48000 and data.shape == (round(frames * 48000 / 44100), 2), "output geometry")
        require(np.isfinite(data).all(), "non-finite output")
        require(sf.info(str(file)).subtype == "FLOAT", "output format")
        audio[stem] = data
    report = {"selection": selection, "passes": expected_passes, "chunks_per_pass": chunks,
              "wall_seconds": wall, "worker_elapsed_seconds": metrics["worker_elapsed_seconds"],
              "torch_cpu_capability": manifest["torch_cpu_capability"], "torch_version": manifest["torch_version"]}
    return report, audio


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--models-root", required=True, type=Path)
    parser.add_argument("--evidence", required=True, type=Path)
    parser.add_argument("--threads", type=int, default=2, choices=range(1,33))
    parser.add_argument("--all-profiles", action="store_true", help="Extend FT/MDX checks to every installed profile")
    args = parser.parse_args()
    args.models_root = args.models_root.resolve()
    evidence = args.evidence.resolve()
    evidence.parent.mkdir(parents=True, exist_ok=True)
    report = {"status": "RUNNING", "threads": args.threads, "logical_cpus": os.cpu_count(),
              "fixture_seconds": 6, "sample_rate": 48000, "atol": 1e-5, "rtol": 1e-4,
              "note": "One fresh process per case; timing includes setup and hash checks, not a warm or musical-quality benchmark.",
              "profiles": {}}
    def save():
        evidence.write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf-8")
    save()
    try:
        with tempfile.TemporaryDirectory(prefix="mr-real-ab-") as temp:
            root = Path(temp)
            source = root / "synthetic.wav"
            fixture(source)
            for profile in PROFILES:
                model_id = profile["id"]
                if not args.all_profiles and model_id not in (FT, MDX):
                    continue
                work = root / model_id
                work.mkdir()
                roles = profile["stems"]
                entry = {"cases": [], "status": "RUNNING"}
                report["profiles"][model_id] = entry
                save()
                full, reference = execute_case(work, profile, roles, args.models_root, source, args.threads, "full", True)
                entry["baseline"] = full
                save()
                print("A/B baseline " + json.dumps({"model": model_id, **full}, allow_nan=False), flush=True)
                if model_id == FT:
                    subsets = [["Bass"], ["Vocals"], ["Drums", "Bass"], ["Drums", "Bass", "Other"]]
                elif model_id == MDX:
                    subsets = [[role] for role in roles] + [roles]
                else:
                    subsets = [[roles[0]], [roles[-1]]]
                    if len(roles) > 2:
                        subsets.append(roles[:2])
                for i, selected in enumerate(subsets):
                    measured, audio = execute_case(work, profile, selected, args.models_root, source, args.threads, f"selected-{i}")
                    measured["comparison"] = {}
                    entry["cases"].append(measured)
                    for stem in selected:
                        delta = audio[stem].astype(np.float64) - reference[stem].astype(np.float64)
                        measured["comparison"][stem] = {"max_abs_error": float(np.max(np.abs(delta))),
                            "rms_error": float(np.sqrt(np.mean(delta**2)))}
                        save()
                        np.testing.assert_allclose(audio[stem], reference[stem], rtol=report["rtol"], atol=report["atol"],
                                                   err_msg=f"{model_id}/{selected}/{stem}")
                    measured["wall_speedup"] = full["wall_seconds"] / measured["wall_seconds"]
                    save()
                    print("A/B result " + json.dumps({"model": model_id, **measured}, allow_nan=False), flush=True)
                entry["status"] = "PASS"
                save()
        report["status"] = "PASS"
    except Exception as error:
        report["status"] = "FAIL"
        report["error"] = str(error)
        raise
    finally:
        save()
    print("PASS real selected-stem A/B; evidence:", evidence, flush=True)


if __name__ == "__main__":
    main()
