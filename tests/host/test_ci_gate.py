#!/usr/bin/env python3
"""Host test of what a CI run runs (scripts/ci-gate.py, make host-test).

The gate skips the two long acceptance tests on a pull request that changes
no path they exercise. What it must keep true:
- a push to main and a run by hand run everything, whatever changed;
- a label other than full-ci runs nothing, and full-ci runs everything;
- a change to the file system, storage, memory, the build or CI runs the
  long tests;
- a new driver's lines in the lists every driver adds itself to
  (REGISTRIES) do not, and neither does the boot test's own harness or
  another acceptance test's script;
- a script the long tests run, their own or one they import, does;
- the long tests' scripts are found from the tree, and a name in LONG_TESTS
  that is no file there is an error, not a test that never runs again.
"""
import importlib.util
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
spec = importlib.util.spec_from_file_location("ci_gate", os.path.join(ROOT, "scripts", "ci-gate.py"))
gate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gate)

CHECKS = 0
FAILURES = []


def check(ok, what):
    global CHECKS
    CHECKS += 1
    if not ok:
        FAILURES.append(what)
        print(f"FAIL: {what}")


def decide(changed, event="pull_request", action="synchronize", label="", labels=()):
    env = {"EVENT": event, "ACTION": action, "LABEL": label, "LABELS": json.dumps(list(labels))}
    return gate.decide(env, lambda: changed)[:2]


# What PR #702 (a network driver) changed that the gate lists, and PR #707's (a file system read through the
# Linux personality) list files and harness lines.
DRIVER = ["build/module.mk", "scripts/cee-gen.py", "drivers/network/ena.cee", "docs/drivers/ena/design.md"]
LISTS = ["scripts/cee-gen.py", "scripts/qemu-run.sh", "tests/boot/run_boot_test.py"]


def test_main_and_a_run_by_hand_run_everything():
    check(decide(DRIVER, event="push") == (True, True), "a push to main runs the long tests whatever changed")
    check(decide([], event="workflow_dispatch") == (True, True), "a run by hand runs the long tests")


def test_labels():
    check(decide(DRIVER, action="labeled", label="bug", labels=["bug"]) == (False, False),
          "a label other than full-ci runs nothing")
    check(decide(DRIVER, action="labeled", label="full-ci", labels=["full-ci"]) == (True, True),
          "the full-ci label runs the long tests on a change that would skip them")
    check(decide(DRIVER, labels=["full-ci"]) == (True, True), "a later push to a full-ci pull request runs them too")


def test_the_paths_the_long_tests_exercise_run_them():
    for path in ["kernel-services/filesystem/cosmofs/cosmofs_dir.cee", "kernel-services/vfs/pagecache.cee",
                 "kernel/block/blk.cee", "kernel/memory/vmm.c", "drivers/virtio/virtio_scsi.cee", "boot/uefi/acpi.c",
                 "userland/system/blkdevs.c", "pkg/pkg.mk", "Makefile", "build/config.mk", "build/rules.mk",
                 "ci/Dockerfile", "scripts/mkimage.sh", "scripts/ci-gate.py", ".github/workflows/ci.yml",
                 "tools/fetch-release.py"]:
        check(decide(["README.md", path]) == (True, True), f"a change to {path} runs the long tests")


def test_a_new_driver_in_the_lists_does_not():
    check(decide(DRIVER) == (True, False), "a driver added to build/module.mk and scripts/cee-gen.py skips the long tests")
    check(decide(LISTS) == (True, False), "the lists and the boot test's harness alone skip the long tests")
    check(decide(DRIVER + ["kernel/block/blk.cee"]) == (True, True),
          "a list changed beside a path the long tests exercise still runs them")
    for path in gate.REGISTRIES:
        check(any(path.startswith(h) for h in gate.HEAVY_PATHS), f"{path} is under HEAVY_PATHS, or it need not be a registry")
        check(os.path.exists(os.path.join(ROOT, path)), f"the registry {path} is a file of this tree")


def test_the_long_tests_own_scripts_run_them():
    scripts = gate.long_test_scripts()
    for path in gate.LONG_TESTS + ["tests/boot/install_test.py", "tests/boot/be_test.py", "tests/boot/upgrade_test.py",
                                   "scripts/modsign.py", "scripts/mkmanifest.py"]:
        check(path in scripts, f"{path} is a script the long tests run")
        check(decide([path]) == (True, True), f"a change to {path} runs the long tests")
    for path in ["tests/boot/run_boot_test.py", "tests/boot/cloud_test.py", "tests/boot/ports_test.py",
                 "tests/boot/selfhost_test.py", "tests/boot/test_boot_deadline.py"]:
        check(path not in scripts, f"{path} is not a script the long tests run")
        check(decide([path]) == (True, False), f"a change to {path} alone skips the long tests")
    check(all(os.path.exists(os.path.join(ROOT, p)) for p in scripts), "every script found is a file of this tree")


def test_imports_are_followed_and_a_missing_long_test_is_an_error():
    with tempfile.TemporaryDirectory() as root:
        os.makedirs(os.path.join(root, "tests", "boot"))
        os.makedirs(os.path.join(root, "scripts"))
        files = {
            "tests/boot/large_test.py": "import os\nimport helper\nfrom signer import sign\n",
            "tests/boot/encrypt_test.py": "from helper import Boot\n",
            "tests/boot/helper.py": "import deeper\n",
            "tests/boot/deeper.py": "import helper\n",   # a cycle ends
            "tests/boot/other_test.py": "import helper\n",
            "scripts/signer.py": "import json\n",
            "scripts/unused.py": "",
        }
        for path, text in files.items():
            with open(os.path.join(root, path), "w", encoding="utf-8") as f:
                f.write(text)
        found = gate.long_test_scripts(root)
        check(found == ["scripts/signer.py", "tests/boot/deeper.py", "tests/boot/encrypt_test.py", "tests/boot/helper.py",
                        "tests/boot/large_test.py"], f"imports are followed through both directories ({found})")
        os.remove(os.path.join(root, "tests/boot/encrypt_test.py"))
        try:
            gate.long_test_scripts(root)
            check(False, "a long test's script that is not in the tree is an error")
        except OSError:
            check(True, "a long test's script that is not in the tree is an error")


if __name__ == "__main__":
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
    print(f"{CHECKS - len(FAILURES)} of {CHECKS} checks passed")
    sys.exit(1 if FAILURES else 0)
