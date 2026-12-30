"""Exercise only the published CLI and output formats. No DAW or installed plugins."""
import cmath
import csv
import json
import math
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

exe, gain, peak = map(Path, sys.argv[1:])
here = Path(__file__).parent


def invoke(*args, expected=0):
    p = subprocess.run([exe, *args], capture_output=True, timeout=90)
    assert p.returncode == expected, (args, p.returncode, p.stdout, p.stderr)
    return p.stdout


def run(folder, cfg, failed=0):
    path = folder.with_suffix(".json")
    path.write_text(json.dumps(cfg), encoding="utf-8")
    invoke("run", path, folder, expected=int(bool(failed)))
    summary = json.loads((folder / "summary.json").read_bytes())
    assert summary["failed"] == failed, summary
    html = (folder / "index.html").read_text(encoding="utf-8")
    assert html.count("<tr>") == len(summary["runs"])+1
    assert "magnitude.svg" in html
    return summary["runs"]


def scenario(name):
    return json.loads((here / (name + ".json")).read_bytes())


def check_analytic(folder):
    # Independent bilinear transform of an analogue bell and Butterworth pair.
    for index in ("0001", "0006"):
        with (folder / index / "eq.csv").open() as f:
            checked = 0
            for i, row in enumerate(csv.DictReader(f)):
                hz = float(row["hz"])
                if i % 53 or not 100 < hz < 15000:
                    continue
                fc = 1500 if index == "0001" else 750
                s = 1j * math.tan(math.pi*hz/48000) / math.tan(math.pi*fc/48000)
                if index == "0001":
                    a = 10**(6/40)
                    h = (s*s+s*a/2+1)/(s*s+s/(2*a)+1)
                else:
                    h = 1/(s*s+math.sqrt(2)*s+1)
                db = 20*math.log10(abs(h))
                phase = math.degrees(cmath.phase(h))
                assert abs(float(row["nativeDb"])-db) < .002, (hz, row, db)
                assert abs(math.remainder(float(row["nativeDegrees"])-phase, 360)) < .02
                checked += 1
            assert checked > 150
    for name in ("waveform", "magnitude", "phase"):
        svg = ET.parse(folder / "0001" / (name + ".svg"))
        assert len(svg.findall("{*}polyline")) == 2


with tempfile.TemporaryDirectory(dir=Path.cwd(), prefix="Lab test ") as temp:
    root = Path(temp)
    assert b"inspect" in invoke("--help")
    for vst, pid in [(gain, 100), (peak, 10)]:
        meta = json.loads(invoke("inspect", vst))["classes"][0]
        assert meta["version"] == "1.0" and len(meta["classId"]) == 32
        assert meta["parameters"][0]["id"] == pid

    filters = scenario("filters")
    results = run(root/"filters", filters)
    check_analytic(root/"filters")
    for kind, field in [("lowpass", "nativeEq"), ("highpass", "referenceEq")]:
        eq = results[5]["result"][field]
        assert eq["shape"] == kind and abs(eq["cutoffHz"]-750) < .1
        assert -12.2 < eq["slopeDbPerOctaveOutward"] < -11.5
    cfg = scenario("peak")
    cfg["plugin"] = str(peak)
    cfg["warmupBlocks"] = 32
    rows = run(root/"peak", cfg)
    assert len(rows) == 18
    for i, row in enumerate(rows):
        result = row["result"]
        assert result["warmupBlocks"] == 32
        ref = result["reference"]
        assert ref["reportedLatency"] == ref["alignedBy"] == 17
        assert ref["processMs"] > 0 and ref["renderCyclesPerFrame"] > 0
        if i < 12:
            bell = result["referenceEq"]
            assert abs(bell["centerHz"]-1500) <= result["binHz"]
            assert abs(bell["q"]-2) < .001
            assert abs(bell["gainDb"]-(-6 if i < 6 else 6)) < .001
            assert result["maxError"] < 1e-6 and result["maxAbsDb"] < .001
        else:
            assert 1.9 < result["maxAbsDb"] < 2 and result["maxAbsDegrees"] > 6

    # The first native channel-strip EQ profile must remain identical to itself;
    # independent models must have distinct responses at identical settings.
    rows = run(root/"console-eq", scenario("console-eq"))
    assert len(rows) == 18
    for row in rows:
        result = row["result"]
        model = row["conditions"]["name"]
        if model == "classic":
            assert result["maxError"] == 0 and result["maxAbsDb"] == 0
        else:
            assert result["maxAbsDb"] > .2
        assert result["native"]["processMs"] > 0
    cfg = scenario("fixture")
    cfg.update(plugin=str(gain), rates=[48000], blocks=[127], samples=4096,
               signals=filters["signals"], cases=cfg["cases"][:2])
    for name in ("first", "repeat"):
        rows = run(root/name, cfg)
        assert len(rows) == 10
        for i, row in enumerate(rows):
            result = row["result"]
            assert result["reference"]["parameters"][0]["normalized"] == (.25 if i<5 else .5)
            assert result["maxError"] == 0
            data = (root/name/row["directory"]/"waveform.csv").read_bytes()
            assert data == (root/"first"/row["directory"]/"waveform.csv").read_bytes()
    cfg.update(signals=["impulse"], timeoutMs=3000)
    good = cfg["cases"][0]
    bad = []
    for mode in ("crash", "hang"):
        copy = root / (mode + ".vst3")
        shutil.copyfile(gain, copy)
        bad.append(dict(good, plugin=str(copy)))
    cfg["cases"] = bad + [dict(good, parameters={"999": .2}), good]
    rows = run(root/"faults", cfg, failed=3)
    assert "Worker failed" in rows[0]["error"], rows[0]
    assert "timeout" in rows[1]["error"]
    assert "Unknown parameter" in rows[2]["error"]
    assert rows[3]["result"]["maxError"] == 0
    invoke("run", root/"faults.json", root/"faults", expected=1)
    print("PASS analytic EQ, delay, sweep, repeatability, crash/timeout recovery")
