"""Test-only installation of the single native executable and its Qt module."""
from pathlib import Path
import subprocess
import os

def qa_fixture_root(binary):
    binary=Path(binary).resolve(strict=True)
    assert binary.name == 'myfm' and binary.is_file(), binary
    layout=binary.parent
    if layout.name=='qa':
        layout=layout.parent
        assert layout.name=='build', layout
    else:
        assert layout.name in ('build','bin'), layout
    root=layout.parent
    assert root != Path('/') and root.stat().st_uid==os.geteuid(), root
    return root

def install_gui(source,destination,*,mock=None):
    source=Path(source);destination=Path(destination)
    module=source.parent/'libmyfm_gui.so'
    assert source.is_file() and module.is_file(),(source,module)
    assert destination.parent.is_dir(),destination
    for original,copy in ((source,destination),(module,destination.parent/module.name)):
        subprocess.run(['cp','--reflink=auto','--preserve=mode',str(original),str(copy)],check=True)

    # Explicit, QA-only worker receipt. Release binaries ignore this variable.
    # Match the shared QA provenance helper: actual nested build/qa layout
    # has its private explicit worker fixture under target/qa; relocated
    # build/myfm retains the deliberate synthetic peer path.
    if destination.parent.name=="qa" and destination.parent.parent.name=="build":
        default=destination.parent.parent.parent/"target/qa/myfm"
    else:
        default=destination.parent.parent/"target/release/myfm-core"
    os.environ["MYFM_TEST_CORE"]=str(Path(mock) if mock else default)
