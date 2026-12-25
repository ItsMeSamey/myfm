"""A failed local cp/mv can touch files without a completion receipt."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CORE = Path(os.environ.get("MYFM_CORE", ROOT / "target/release/myfm-core")).resolve()
FAKE = r'''#!/usr/bin/python3
import os, pathlib, sys
root = pathlib.Path(os.environ["MYFM_PARTIAL_FIXTURE_ROOT"]).resolve()
source, destination = map(pathlib.Path, sys.argv[-2:])
assert source.resolve().is_relative_to(root)
assert destination.resolve().is_relative_to(root)
assert not destination.exists()
destination.mkdir()
(destination / "partial").write_bytes(b"incomplete output")
if pathlib.Path(sys.argv[0]).name == "mv":
    # Simulate a failed cross-device move after a selected source changed.
    # Only fixture bytes are affected; retain the source directory itself.
    (source / "payload").unlink()
sys.exit(9)
'''


def changed(result):
    return [json.loads(line[8:]) for line in result.stdout.splitlines() if line.startswith("changed ")]


def failed(result):
    assert result.returncode != 0, result
    assert not any(line.startswith(("undo ", "undo-copy ", "move-consumed ")) for line in result.stdout.splitlines()), result.stdout


def run(work, mode):
    source_dir, dest_dir, bin_dir = (work / p for p in ("source", "destination", "bin"))
    for p in (source_dir, dest_dir, bin_dir):
        p.mkdir(parents=True)
    source = source_dir / "item"
    source.mkdir()
    (source / "payload").write_bytes(b"original fixture only")
    for program in ("cp", "mv"):
        shim = bin_dir / program
        shim.write_text(FAKE)
        shim.chmod(0o700)
    env = dict(os.environ, PATH=str(bin_dir) + os.pathsep + os.environ["PATH"],
               MYFM_PARTIAL_FIXTURE_ROOT=str(work.resolve()))
    dest = source_dir if mode == "duplicate" else dest_dir
    op = "move" if mode == "move" else "copy"
    if mode == "collision":
        (dest / source.name).mkdir()
    result = subprocess.run([CORE, "batch-progress", op, dest, source], env=env,
                            capture_output=True, text=True, timeout=5)
    failed(result)
    records = changed(result)
    if mode == "collision":
        assert records == [], records  # preflight rejected, no attempted transfer
        assert list((dest / source.name).iterdir()) == []
    elif mode == "duplicate":
        assert records == [{"path": str(source_dir), "recursive": True}], records
        assert not (source_dir / "item (copy)").exists()
    else:
        expected = [{"path": str(dest / source.name), "recursive": True}]
        if mode == "move":
            expected.insert(0, {"path": str(source), "recursive": True})
        assert records == expected, records
        assert (dest / source.name / "partial").read_bytes() == b"incomplete output"
    assert source.is_dir()
    if mode == "move":
        assert not (source / "payload").exists()
    else:
        assert (source / "payload").read_bytes() == b"original fixture only"
    print(f"LOCAL_PARTIAL_TRANSFER_INVALIDATION {mode} PASS")


if __name__ == "__main__":
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="partial-transfer-") as tmp:
        for mode in ("copy", "move", "duplicate", "collision"):
            run(Path(tmp) / mode, mode)
