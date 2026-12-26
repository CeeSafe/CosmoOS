#!/usr/bin/env python3
"""
ci-gate.py - what a CI run runs (docs/build/testing.md, "Which jobs a pull
request runs").

CI's `gate` job runs this first and every other job follows its outputs:

  run=false    a pull request was labelled with a label other than full-ci:
               nothing changed, so nothing runs (the run the push started
               stands).
  heavy=true   the two long acceptance tests run: the large-file test and
               the encrypted root's `encrypt` part (each about an hour or
               40 minutes of QEMU under TCG). They always run on a push to
               main and when run by hand; on a pull request, when it
               carries the full-ci label or changes a path they exercise:
               one under HEAVY_PATHS that is not a list every new driver
               adds itself to (REGISTRIES), or a script the two tests
               themselves run (long_test_scripts).

Everything else runs on every pull request. A regression the gate lets
through on a pull request is caught by the push to main that merges it.

Inputs, from the workflow's environment: EVENT (github.event_name), ACTION
(github.event.action), LABEL (the label just added, for `labeled`), LABELS
(the pull request's labels, a JSON list of names), BASE and HEAD (the pull
request's base and head commits). Outputs go to $GITHUB_OUTPUT when set,
and a line saying why to stdout.

    python3 scripts/ci-gate.py            # in CI
    EVENT=pull_request BASE=origin/main HEAD=HEAD LABELS='[]' python3 scripts/ci-gate.py   # locally
"""

import ast
import json
import os
import subprocess
import sys

FULL_CI = "full-ci"

# A changed path under one of these (or equal to one) runs the long tests on a pull request: the file system, the
# block and storage layers and their drivers, memory (the page cache and its dirty bound), booting and boot
# environments, installing, upgrading and keys, and the build and CI. The tests' own scripts are not listed:
# long_test_scripts finds them.
HEAVY_PATHS = [
    "kernel-services/filesystem/cosmofs/",
    "kernel-services/vfs/",
    "kernel-services/storage/",
    "kernel/block/",
    "kernel/memory/",
    "kernel/include/kernel/cosmofs.h",
    "kernel/include/kernel/vfs.h",
    "kernel/include/uapi/cosmo/blkctl.h",
    "kernel/include/uapi/cosmo/fsctl.h",
    "kernel/include/uapi/cosmo/keyslot.h",
    "drivers/storage/",
    "drivers/nvme/",
    "drivers/virtio/",
    "boot/",
    "userland/system/",
    "userland/lib/fskey.",
    "userland/lib/keyslot.",
    "pkg/",
    "tools/fetch-release.py",
    "tools/keys/",
    "Makefile",
    "build/",
    "ci/",
    "scripts/",
    ".github/workflows/ci.yml",
]


# The lists a new driver, module or QEMU device adds itself to. They are under HEAVY_PATHS (build/, scripts/), and until
# 2026-12-26 a line added to one ran the long tests: sixteen pull requests of 2026-12-25 and 26 (#694 to #699, #702
# to #709, #711, #712) each ran them, eight for these files and tests/boot/run_boot_test.py alone (#696 to #699, #702
# to #704, #707). Every job of a run builds through the first two and every boot, the encrypted root's other parts
# among them, starts through the third, so a mistake in one fails those jobs. What only the long tests would show is
# left to main's run after the merge, or to the full-ci label.
REGISTRIES = [
    "build/module.mk",
    "scripts/cee-gen.py",
    "scripts/qemu-run.sh",
]

# The two long tests' scripts (Makefile: test-large, test-encrypt), and where the modules they import are looked for
# (each puts its own directory on sys.path, and tests/boot/install_test.py adds scripts/).
LONG_TESTS = ["tests/boot/large_test.py", "tests/boot/encrypt_test.py"]
IMPORT_DIRS = ["tests/boot", "scripts"]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def long_test_scripts(root: str = ROOT) -> list[str]:
    """The long tests' scripts and every script of this tree they import, directly or through another, as paths from
    the top: what a change to tests/boot/ must touch to run them. The boot test's harness (run_boot_test.py) and the
    other acceptance tests' scripts are not among them. A script named in LONG_TESTS must exist: a rename that left
    the name here would otherwise skip the long tests for good."""
    found: list[str] = []
    todo = list(LONG_TESTS)
    while todo:
        path = todo.pop()
        if path in found:
            continue
        found.append(path)
        with open(os.path.join(root, path), encoding="utf-8") as f:
            tree = ast.parse(f.read(), path)
        names = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                names.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module and node.level == 0:
                names.add(node.module.split(".")[0])
        for name in sorted(names):
            for d in IMPORT_DIRS:
                candidate = f"{d}/{name}.py"
                if os.path.exists(os.path.join(root, candidate)):
                    todo.append(candidate)
                    break
    return sorted(found)


def heavy_paths(paths: list[str], scripts: list[str] | None = None) -> list[str]:
    """The changed paths that run the long tests. `scripts` is long_test_scripts(), read from the tree when not
    given."""
    if scripts is None:
        scripts = long_test_scripts()
    listed = [p for p in paths if any(p == h or (h.endswith(("/", ".")) and p.startswith(h)) for h in HEAVY_PATHS)]
    return [p for p in paths if (p in listed and p not in REGISTRIES) or p in scripts]


def decide(env: dict[str, str], changed) -> tuple[bool, bool, str]:
    """(run, heavy, why); `changed` is called for the changed paths only when they matter."""
    event, action = env.get("EVENT", ""), env.get("ACTION", "")
    if event != "pull_request":
        return True, True, f"{event or 'a run'}: everything runs"
    if action == "labeled" and env.get("LABEL", "") != FULL_CI:
        return False, False, f"labelled '{env.get('LABEL', '')}': nothing to run"
    if FULL_CI in json.loads(env.get("LABELS") or "[]"):
        return True, True, f"the pull request is labelled {FULL_CI}: everything runs"
    hits = heavy_paths(changed())
    if hits:
        more = f" and {len(hits) - 3} more" if len(hits) > 3 else ""
        return True, True, f"the long tests run: {', '.join(hits[:3])}{more} changed"
    return True, False, (f"the long tests are skipped: no path they exercise changed "
                         f"(label the pull request {FULL_CI} to run them)")


def changed_paths(base: str, head: str) -> list[str]:
    out = subprocess.run(["git", "diff", "--name-only", f"{base}...{head}"], check=True, capture_output=True,
                         text=True).stdout
    return [line for line in out.splitlines() if line]


def main() -> int:
    env = dict(os.environ)
    run, heavy, why = decide(env, lambda: changed_paths(env["BASE"], env["HEAD"]))
    print(f"ci-gate: {why}")
    target = env.get("GITHUB_OUTPUT")
    if target:
        with open(target, "a", encoding="utf-8") as f:
            f.write(f"run={'true' if run else 'false'}\nheavy={'true' if heavy else 'false'}\n")
    else:
        print(f"run={'true' if run else 'false'} heavy={'true' if heavy else 'false'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
