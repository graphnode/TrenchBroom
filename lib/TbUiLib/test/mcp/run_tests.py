"""Runs the MCP server tests, each in a new TrenchBroom with a fresh copy of its map.

usage: python run_tests.py path/to/TrenchBroom[.exe] [test.py ...]

TrenchBroom's MCP server must be enabled in its preferences on the default port, Qt must
be on the PATH if the build needs it, and the Starch tests need the Starch game set up.
Images the tests save go to MCP_TEST_OUT, by default a folder in the temp directory.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = {
    "generic_smoke.py": "generic_empty.map",
    "generic_open.py": "generic_empty.map",
    "generic_groups_views.py": "generic_empty.map",
    "starch_build.py": "starch_empty.map",
    "starch_problems.py": "starch_empty.map",
    "starch_player.py": "starch_empty.map",
    "starch_stretch.py": "starch_edit_base.map",
    "starch_move_opening.py": "starch_edit_base.map",
}


def server_is_up():
    try:
        urllib.request.urlopen(urllib.request.Request("http://127.0.0.1:6767/mcp", data=b"{}"), timeout=1)
    except urllib.error.HTTPError:
        return True
    except OSError:
        return False
    return True


def run(editor, script, map_name, workdir):
    map_path = os.path.join(workdir, map_name)
    shutil.copy(os.path.join(HERE, "maps", map_name), map_path)
    editor_process = subprocess.Popen([editor, map_path], cwd=os.path.dirname(editor))
    try:
        deadline = time.monotonic() + 60
        while not server_is_up():
            if time.monotonic() > deadline or editor_process.poll() is not None:
                print(f"{script}: TrenchBroom's MCP server didn't come up")
                return False
            time.sleep(0.5)
        return subprocess.run([sys.executable, os.path.join(HERE, script)]).returncode == 0
    finally:
        editor_process.kill()
        editor_process.wait()
        # the next editor must not find this one's server still listening
        while server_is_up():
            time.sleep(0.2)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    editor = os.path.abspath(sys.argv[1])
    scripts = sys.argv[2:] or list(TESTS)
    if server_is_up():
        sys.exit("Close the TrenchBroom that is already running: the tests need port 6767")
    failed = []
    with tempfile.TemporaryDirectory() as workdir:
        for script in scripts:
            ok = run(editor, script, TESTS[script], workdir)
            print(f"{'PASS' if ok else 'FAIL'} {script}")
            if not ok:
                failed.append(script)
    sys.exit(f"{len(failed)} failed: {', '.join(failed)}" if failed else 0)


if __name__ == "__main__":
    main()
