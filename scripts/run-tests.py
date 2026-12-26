"""Run the native_sim snapshot tests in tests/.

Usage: python3 scripts/run-tests.py [case-directory ...]

Runs inside the ZMK build container (see README.md). The ZMK workspace from
west.yml is kept in .zmk/ and the builds in build/tests/.
"""

from pathlib import Path
import difflib
import re
import shutil
import subprocess
import sys


repo = Path(__file__).resolve().parents[1]
workspace = repo / ".zmk"
output = repo / "build/tests"


def prepare_workspace():
    config = workspace / "config"
    config.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(repo / "west.yml", config / "west.yml")
    if not (workspace / ".west").is_dir():
        subprocess.run(("west", "init", "-l", "config"), cwd=workspace, check=True)
    subprocess.run(("west", "update", "--fetch-opt=--filter=tree:0"), cwd=workspace, check=True)


def run_case(case):
    name = str(case.relative_to(repo / "tests"))
    build_dir = output / name
    build_dir.mkdir(parents=True, exist_ok=True)
    args = ["west", "build", "-p", "always", "-s", "zmk/app", "-d", str(build_dir),
            "-b", "native_sim//zmk_test_mock", "--",
            "-DCONFIG_ASSERT=y",
            f"-DZephyr_DIR={workspace / 'zephyr/share/zephyr-package/cmake'}",
            f"-DZMK_EXTRA_MODULES={repo};{repo / 'tests/module'}",
            f"-DZMK_CONFIG={case}"]
    if (extra := case / "extra-cmake-args").is_file():
        args.extend(extra.read_text().split())
    with open(build_dir / "build.log", "w") as log:
        if subprocess.run(args, cwd=workspace, stdout=log, stderr=subprocess.STDOUT).returncode:
            print(f"BUILD FAIL {name}: see {build_dir / 'build.log'}")
            return False

    run = subprocess.run([build_dir / "zephyr/zmk.exe"], capture_output=True, text=True)
    lines = [re.sub(r".*> ", "", line, count=1) for line in run.stdout.splitlines()]
    (build_dir / "keycode_events.full.log").write_text("\n".join(lines) + "\n")
    events = subprocess.run(["sed", "-n", "-f", case / "events.patterns"],
                            input="\n".join(lines) + "\n", capture_output=True, text=True).stdout
    (build_dir / "keycode_events.log").write_text(events)

    expected = (case / "keycode_events.snapshot").read_text()
    if events.rstrip() == expected.rstrip():
        return True
    print(f"FAIL {name}")
    sys.stdout.writelines(difflib.unified_diff(expected.splitlines(True), events.splitlines(True),
                                               "snapshot", "actual"))
    return False


def main():
    prepare_workspace()
    roots = [Path(arg).resolve() for arg in sys.argv[1:]] or [repo / "tests"]
    cases = sorted({keymap.parent for root in roots for keymap in root.rglob("native_sim.keymap")})
    passed = failed = 0
    for case in cases:
        if run_case(case):
            passed += 1
        else:
            failed += 1
    print(f"pass={passed} fail={failed}")
    sys.exit(1 if failed or not cases else 0)


if __name__ == "__main__":
    main()
