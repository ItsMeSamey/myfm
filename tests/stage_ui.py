#!/usr/bin/env python3
"""Focused synthetic full-archive admission and module-only warm staging."""
import gzip
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("myfm_stage_ui", ROOT / "scripts/stage_ui.py")
stage_ui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage_ui)
MODULE = "native/applications/myfm/"
FILES = {
    MODULE + "LICENSE": b"fixture license",
    MODULE + "main.cpp": b"fixture frontend",
    MODULE + "myfm.pri": b"fixture qmake",
    MODULE + "chrome_metrics.hpp": b"fixture metrics",
    MODULE + "tests/a.cpp": b"fixture test",
    "qt/include/smallthingz/icon_theme.hpp": b"fixture shared resolver",
    "qt/include/smallthingz/system_palette.hpp": b"fixture shared system palette",
    "qt/include/smallthingz/LICENSE-myted": b"fixture shared license",
    "qt/include/smallthingz/desktop_ui.hpp": b"fixture shared controller",
    "qt/include/smallthingz/desktop_theme.hpp": b"fixture shared theme revision",
    "qt/include/smallthingz/sharp_style.hpp": b"fixture shared sharp style declaration",
    "qt/include/smallthingz/tooltip.hpp": b"fixture shared tooltip policy",
    "qt/include/smallthingz/surface_color.hpp": b"fixture shared tooltip surface",
    "qt/include/smallthingz/surface_palette.hpp": b"fixture shared chrome palette",
    "qt/include/smallthingz/scroll_style.hpp": b"fixture shared scrollbar style declaration",
    "qt/include/smallthingz/widgets.hpp": b"fixture shared widget declarations",
    "qt/licenses/MyVid-MIT.txt": b"fixture desktop theme provenance license",
}


def archive(commit, files, extra=()):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:") as tar:
        for path, data in files.items():
            info = tarfile.TarInfo("ui-" + commit + "/" + path)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
        for path, kind, value in extra:
            info = tarfile.TarInfo("ui-" + commit + "/" + path)
            info.type = kind
            if kind == tarfile.SYMTYPE:
                info.linkname = value
                tar.addfile(info)
            elif kind == tarfile.DIRTYPE:
                tar.addfile(info)
            else:
                info.size = len(value)
                tar.addfile(info, io.BytesIO(value))
    return gzip.compress(buf.getvalue(), mtime=0)


def install_inputs(directory, commit, data):
    path = directory / ("archive-" + commit + ".tar.gz")
    path.write_bytes(data)
    digest = hashlib.sha256(data).hexdigest()
    lock = directory / "ui.lock"
    lock.write_bytes(f"_ui_commit={commit}\n_ui_sha256={digest}\n".encode())
    return lock, path, digest


def fingerprint(root):
    return sorted((str(p.relative_to(root)), p.lstat().st_ino,
                   p.lstat().st_mtime_ns, p.lstat().st_mode, p.lstat().st_size)
                  for p in [root, *root.rglob("*")])


def rejects(call):
    try:
        call()
    except (OSError, ValueError, EOFError, tarfile.TarError):
        return
    raise AssertionError("unsafe UI input accepted")


def pkg_lock(directory):
    return subprocess.run(
        ["/bin/bash", "--noprofile", "--norc", "-c",
         'set -eu; startdir=$1; source "$2"; printf "%s %s\n" "$_ui_commit" "$_ui_sha256"',
         "fixture", str(directory), str(ROOT / "PKGBUILD")],
        env={"PATH": "/usr/bin:/bin", "LC_ALL": "C"},
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5,
    )


with tempfile.TemporaryDirectory(prefix="myfm-stage-ui-") as tmp:
    private = Path(tmp)
    cache = private / "cache"
    a, b, c, d = "a" * 40, "b" * 40, "c" * 40, "d" * 40
    # Full verified archive includes unrelated app code but only the
    # canonical selected module can be materialized.
    lock, path, digest = install_inputs(private, a, archive(a, {
        **FILES, "native/applications/other/other.cpp": b"other A",
        "kotlin/ui/View.kt": b"kotlin A",
        "qt/include/smallthingz/unrelated.hpp": b"unrelated A",
    }))
    assert stage_ui.read_lock(lock) == (a, digest)
    shell = pkg_lock(private)
    assert shell.returncode == 0 and shell.stdout.strip() == f"{a} {digest}", shell.stderr
    root = stage_ui.stage(lock, path, cache)
    assert {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file()} == FILES.keys()
    assert all((root / name).read_bytes() == value for name, value in FILES.items())
    assert not (root / "native/applications/other").exists() and not (root / "kotlin").exists()
    before = fingerprint(cache)
    assert stage_ui.stage(lock, path, cache) == root
    assert fingerprint(cache) == before
    lock, second, second_digest = install_inputs(private, b, archive(b, {
        **FILES, "native/applications/other/other.cpp": b"other B",
        "kotlin/ui/View.kt": b"kotlin B",
        "qt/include/smallthingz/unrelated.hpp": b"unrelated B",
    }))
    assert second_digest != digest
    assert stage_ui.stage(lock, second, cache) == root
    assert fingerprint(cache) == before
    print("MYFM_STAGE_ONLY_MODULE_WARM_UNRELATED_COMMIT_REUSE_PASS", flush=True)

    changed = dict(FILES)
    changed[MODULE + "main.cpp"] = b"changed frontend"
    lock, third, _ = install_inputs(private, c, archive(c, changed))
    changed_root = stage_ui.stage(lock, third, cache)
    assert changed_root != root and (changed_root / (MODULE + "main.cpp")).read_bytes() == b"changed frontend"
    assert (root / (MODULE + "main.cpp")).read_bytes() == FILES[MODULE + "main.cpp"]
    assert set(cache.iterdir()) == {root, changed_root}
    shared_changed = dict(FILES)
    header = "qt/include/smallthingz/icon_theme.hpp"
    shared_changed[header] = b"changed shared resolver"
    lock, fourth, _ = install_inputs(private, d, archive(d, shared_changed))
    shared_root = stage_ui.stage(lock, fourth, cache)
    assert shared_root not in (root, changed_root)
    assert (shared_root / header).read_bytes() == shared_changed[header]
    assert (root / header).read_bytes() == FILES[header]
    assert set(cache.iterdir()) == {root, changed_root, shared_root}
    palette_changed = dict(FILES)
    palette = "qt/include/smallthingz/system_palette.hpp"
    palette_changed[palette] = b"changed shared system palette"
    e = "e" * 40
    lock, fifth, _ = install_inputs(private, e, archive(e, palette_changed))
    palette_root = stage_ui.stage(lock, fifth, cache)
    assert palette_root not in (root, changed_root, shared_root)
    assert (palette_root / palette).read_bytes() == palette_changed[palette]
    assert (root / palette).read_bytes() == FILES[palette]
    assert set(cache.iterdir()) == {root, changed_root, shared_root, palette_root}
    revision_changed = dict(FILES)
    revision = "qt/include/smallthingz/desktop_theme.hpp"
    revision_changed[revision] = b"changed shared effective revision policy"
    f = "f" * 40
    lock, sixth, _ = install_inputs(private, f, archive(f, revision_changed))
    revision_root = stage_ui.stage(lock, sixth, cache)
    assert revision_root not in (root, changed_root, shared_root, palette_root)
    assert (revision_root / revision).read_bytes() == revision_changed[revision]
    assert (root / revision).read_bytes() == FILES[revision]
    assert set(cache.iterdir()) == {root, changed_root, shared_root, palette_root, revision_root}
    print("MYFM_STAGE_SHARED_INPUT_DIGEST_PASS", flush=True)
    lock, third, _ = install_inputs(private, c, archive(c, changed))
    (changed_root / (MODULE + "main.cpp")).write_bytes(b"bad cache")
    altered = fingerprint(cache)
    rejects(lambda: stage_ui.stage(lock, third, cache))
    assert fingerprint(cache) == altered
    print("MYFM_STAGE_CHANGED_MODULE_AND_CORRUPT_CACHE_FENCE_PASS", flush=True)

    # Exact hash admission, strict two-line data lock, no shell evaluation.
    evil = private / "should-not-exist"
    for raw in (
        f"_ui_commit={a}\n_ui_sha256={digest}\n$(touch {evil})\n".encode(),
        f"_ui_commit={a}\n_ui_sha256={digest}".encode(),
        f"_ui_commit={a.upper()}\n_ui_sha256={digest}\n".encode(),
        f"_ui_commit={a}\n_ui_sha256={digest}\x00".encode(),
        f"_ui_commit={a}\n_ui_sha256='$(touch {evil})'\n".encode(),
    ):
        lock.write_bytes(raw)
        rejects(lambda: stage_ui.read_lock(lock))
        assert pkg_lock(private).returncode != 0
        assert not evil.exists()
    lock.unlink()
    lock.symlink_to(path)
    rejects(lambda: stage_ui.read_lock(lock))
    assert pkg_lock(private).returncode != 0
    lock.unlink()
    lock.write_bytes(f"_ui_commit={a}\n_ui_sha256={'0' * 64}\n".encode())
    rejects(lambda: stage_ui.stage(lock, path, cache))
    print("MYFM_STAGE_HASH_AND_BOTH_STRICT_NO_SHELL_LOCK_PARSERS_PASS", flush=True)

    # Full path/type validation still guards *unselected* archive entries.
    bad = [
        ("../outside", tarfile.REGTYPE, b"escape"),
        ("native/applications/another/link", tarfile.SYMTYPE, "/etc/passwd"),
        ("native/applications/another/file", tarfile.REGTYPE, b"duplicate"),
        ("native/applications/another", tarfile.REGTYPE, b"file ancestor"),
    ]
    for item in bad:
        data = archive(a, {**FILES, "native/applications/another/file": b"outside module"},
                       [item])
        lock, bad_path, _ = install_inputs(private, a, data)
        rejects(lambda: stage_ui.stage(lock, bad_path, cache))
        assert fingerprint(cache) == altered
    incomplete = dict(FILES)
    del incomplete[MODULE + "LICENSE"]
    lock, bad_path, _ = install_inputs(private, b, archive(b, incomplete))
    rejects(lambda: stage_ui.stage(lock, bad_path, cache))
    assert fingerprint(cache) == altered
    # Every explicitly admitted controller dependency is required, not
    # just the umbrella include. A malformed archive must not create caches.
    for required in sorted(str(path) for path in stage_ui.SHARED):
        incomplete = dict(FILES)
        del incomplete[required]
        lock, bad_path, _ = install_inputs(private, b, archive(b, incomplete))
        rejects(lambda: stage_ui.stage(lock, bad_path, cache))
        assert fingerprint(cache) == altered
    print("MYFM_STAGE_GLOBAL_ARCHIVE_PATH_AND_TYPE_VALIDATION_PASS", flush=True)
