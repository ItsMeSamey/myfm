#!/usr/bin/env python3
"""Collect the selected LDU dependency graph, not every workspace package.

Keep full upstream copyright/license bodies and package/source associations.
Identical bodies are emitted once. Fail on missing notice files rather than
publish a source package with unverifiable attribution.
"""
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import sys


def run(*args):
    return subprocess.check_output(args, text=True)


def selected_packages(metadata):
    packages = {p["id"]: p for p in metadata["packages"]}
    nodes = {n["id"]: n for n in metadata["resolve"]["nodes"]}
    roots = [p["id"] for p in packages.values()
             if p["name"] == "ldu-tui" and p["id"] in metadata["workspace_members"]]
    if len(roots) != 1:
        raise RuntimeError("Expected exactly one ldu-tui workspace package")
    pending, seen = roots.copy(), set()
    while pending:
        key = pending.pop()
        if key in seen:
            continue
        seen.add(key)
        # Build-only dependencies can generate linked code; retain them
        # conservatively, but not tests/dev-only branches.
        pending.extend(dep["pkg"] for dep in nodes[key]["deps"]
                       if any(k["kind"] in (None, "build") for k in dep["dep_kinds"]))
    return sorted((packages[key] for key in seen if key not in roots),
                  key=lambda p: (p["name"], p["version"], p["id"]))


def notice_files(package, root):
    base = Path(package["manifest_path"]).parent.resolve()
    paths = set()
    for child in base.iterdir():
        if child.name.upper().startswith(("LICENSE", "LICENCE", "COPYING", "NOTICE", "COPYRIGHT")):
            if child.is_file():
                paths.add(child)
            elif child.is_dir():
                paths.update(p for p in child.rglob("*") if p.is_file())
    declared = package.get("license_file")
    if declared:
        paths.add(base / declared)
    # Our shared Rust core inherits the merged repository's MIT notice.
    # Do not silently apply this fallback to a vendored third-party crate.
    if (not paths and not package.get("source") and package["name"] == "myfm-usage"
            and base == root / "usage-core"):
        return {"repository LICENSE": (root / "LICENSE").read_bytes()}
    if not paths:
        raise RuntimeError(f"No license notice for {package['name']} {package['version']}")
    files = {}
    for path in sorted(paths):
        path = path.resolve(strict=True)
        if not path.is_relative_to(base) or not path.is_file():
            raise RuntimeError(f"Notice outside dependency source: {path}")
        content = path.read_bytes()
        if not content.strip():
            raise RuntimeError(f"Empty notice: {path}")
        files[path.relative_to(base).as_posix()] = content
    return files


def main(output):
    root = Path(__file__).resolve().parent.parent
    target = next(line.split(": ", 1)[1] for line in run("rustc", "-vV").splitlines()
                  if line.startswith("host: "))
    metadata = json.loads(run("cargo", "metadata", "--locked", "--offline",
                              "--format-version", "1", "--filter-platform", target,
                              "--manifest-path", str(root / "ldu-tui/Cargo.toml")))
    sections, texts = [], {}
    for package in selected_packages(metadata):
        base = Path(package["manifest_path"]).parent.resolve()
        source = package.get("source")
        if source and source.startswith("registry+"):
            source = f"https://crates.io/api/v1/crates/{package['name']}/{package['version']}/download"
        elif source is None:
            source = "Repository path: " + base.relative_to(root).as_posix()
        fields = [f"{package['name']} {package['version']}",
                  f"License expression: {package.get('license') or 'see notices'}",
                  f"Source: {source}"]
        for name, data in notice_files(package, root).items():
            key = hashlib.sha256(data).hexdigest()
            texts.setdefault(key, data)
            fields.append(f"{name}: [{key}]")
        sections.append("\n".join(fields).encode())
    if not sections:
        raise RuntimeError("Empty LDU dependency graph")
    with open(output, "wb") as f, gzip.GzipFile(fileobj=f, mode="wb", filename="", mtime=0) as gz:
        gz.write(b"LDU THIRD-PARTY NOTICES\nVerbatim bodies are keyed by SHA-256.\n\n")
        gz.write(b"\n\n".join(sections))
        for key, data in sorted(texts.items()):
            gz.write(f"\n\n===== [{key}] =====\n".encode())
            gz.write(data)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
