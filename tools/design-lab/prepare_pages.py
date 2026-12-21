"""Build the public Design Lab site from main without publishing application sources."""
import argparse
import json
import re
import shutil
from pathlib import Path

STATIC = {".html", ".css", ".js", ".mjs", ".json", ".svg", ".png", ".jpg",
          ".jpeg", ".webp", ".gif", ".ico", ".woff", ".woff2", ".txt"}
LEGACY = ("index.html", "svg-gallery", "previews", "assets/ui/icons")
CURRENT = ("tools/design-lab", "assets/ui/mr-uds")


def copy_static(source: Path, destination: Path) -> None:
    if source.is_symlink():
        raise ValueError(f"Unexpected symlink: {source}")
    if source.is_file():
        if source.suffix.lower() not in STATIC and not source.name.startswith(("LICENSE", "NOTICE")):
            return
        if source.name.endswith((".test.mjs", ".spec.mjs")):
            return
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, destination)
        return
    if not source.is_dir():
        raise FileNotFoundError(source)
    for child in source.iterdir():
        copy_static(child, destination / child.name)


def version_track_header_entry(lab: Path, revision: str) -> None:
    # Pages and browsers can cache HTML and modules independently. Bind the
    # entry point and its imports to the same snapshot on every publication.
    modules = re.compile(r"""(?P<quote>['"])(?P<path>\./[\w./-]+\.m?js)(?P=quote)""")
    for name in ("app.js", "layout-package.mjs"):
        entry = lab / name
        entry.write_text(modules.sub(
            lambda m: f"{m['quote']}{m['path']}?v={revision}{m['quote']}",
            entry.read_text(encoding="utf-8")), encoding="utf-8")
    page = lab / "index.html"
    html = page.read_text(encoding="utf-8")
    for path in ("app.js", "styles.css"):
        ref = f'"./{path}"'
        if ref not in html:
            raise ValueError(f"Track Header is missing its asset reference: {path}")
        html = html.replace(ref, f'"./{path}?v={revision}"')
    page.write_text(html, encoding="utf-8")


def prepare(source: Path, legacy: Path, output: Path, revision: str) -> None:
    if not re.fullmatch(r"[a-f0-9]{40}", revision):
        raise ValueError("Expected full Git commit SHA")
    output.mkdir(parents=True, exist_ok=False)
    for path in LEGACY:
        copy_static(legacy / path, output / path)
    for path in CURRENT:
        copy_static(source / path, output / path)
    lab = output / "tools/design-lab"
    assets = output / "assets/ui/mr-uds"
    manifest = json.loads((assets / "manifest.json").read_text(encoding="utf-8"))
    seen = set()
    for entry in manifest["assets"]:
        asset_id, path = entry["id"], entry["file"]
        if asset_id in seen or not re.fullmatch(r"svg/[a-zA-Z0-9_/-]+\.svg", path):
            raise ValueError(f"Invalid asset: {asset_id}: {path}")
        seen.add(asset_id)
        if not (assets / path).is_file():
            raise FileNotFoundError(path)
    for path in ("index.html", "app.js", "layout-model.mjs", "components.html",
                 "components.json", "icons.html", "icons.js", "live/index.html"):
        if not (lab / path).is_file():
            raise FileNotFoundError(path)
    if not (assets / "layouts/mr-track-header-fader-skins.json").is_file():
        raise FileNotFoundError("Track Header fader skins")
    if not (assets / "layouts/mr-track-panel-layout-v1.json").is_file():
        raise FileNotFoundError("Approved Track Header layout")
    registry = json.loads((lab / "components.json").read_text(encoding="utf-8"))
    for entry in registry["components"]:
        path = source / entry["source"]
        if not path.is_file() or entry["symbol"] not in path.read_text(encoding="utf-8"):
            raise ValueError(f"Inventory source missing: {entry['id']}")
    version_track_header_entry(lab, revision)
    (lab / "revision.json").write_text(json.dumps({"commit": revision, "assetCount": len(seen)})+"\n", encoding="utf-8")
    (output / ".nojekyll").touch()
    print(f"Prepared {len(seen)} registered assets at {revision}; no application sources copied")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "legacy", "output"):
        parser.add_argument("--"+name, type=Path, required=True)
    parser.add_argument("--revision", required=True)
    args = parser.parse_args()
    prepare(args.source, args.legacy, args.output, args.revision)
