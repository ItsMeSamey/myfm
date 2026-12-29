"""Test-only installation of the single native executable and its Qt module."""
from pathlib import Path
import subprocess
import os

def install_gui(source,destination,*,mock=None):
    source=Path(source);destination=Path(destination)
    module=source.parent/'libmyfm_gui.so'
    assert source.is_file() and module.is_file(),(source,module)
    assert destination.parent.is_dir(),destination
    for original,copy in ((source,destination),(module,destination.parent/module.name)):
        subprocess.run(['cp','--reflink=auto','--preserve=mode',str(original),str(copy)],check=True)

    # Explicit, QA-only worker receipt. Release binaries ignore this variable.
    os.environ["MYFM_TEST_CORE"]=str(Path(mock) if mock else destination.parent.parent/"target/release/myfm-core")
