import importlib.util
from pathlib import Path
import unittest

SPEC = importlib.util.spec_from_file_location(
    "collector", Path(__file__).resolve().parents[1] / "collect-ldu-notices.py")
collector = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(collector)


class PackageGraphTest(unittest.TestCase):
    def test_selected_ldu_excludes_gui_and_dev_dependency(self):
        ids = ["ldu-tui", "myfm-usage", "crossterm", "codegen", "dev", "myfm-core", "myfm-ui"]
        packages = [{"id": name, "name": name, "version": "1"} for name in ids]

        def dep(name, kind=None):
            return {"pkg": name, "dep_kinds": [{"kind": kind}]}

        graph = {"ldu-tui": [dep("myfm-usage"), dep("crossterm"), dep("dev", "dev")],
                 "crossterm": [dep("codegen", "build")],
                 "myfm-core": [dep("myfm-ui"), dep("myfm-usage")]}
        metadata = {"packages": packages, "workspace_members":
                    ["ldu-tui", "myfm-usage", "myfm-core", "myfm-ui"],
                    "resolve": {"nodes": [{"id": i, "deps": graph.get(i, [])} for i in ids]}}
        self.assertEqual([p["name"] for p in collector.selected_packages(metadata)],
                         ["codegen", "crossterm", "myfm-usage"])

    def test_missing_tui_root_fails(self):
        metadata = {"packages": [], "workspace_members": [], "resolve": {"nodes": []}}
        with self.assertRaises(RuntimeError):
            collector.selected_packages(metadata)


if __name__ == "__main__":
    unittest.main()
