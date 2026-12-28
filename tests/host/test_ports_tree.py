#!/usr/bin/env python3
"""ports/ports/tree: the recipes that `pkg build` builds on the system from a
source archive (docs/pkg/design.md, "Built on the system"). Each names the
version, the address and the SHA-256 that the makefile of the same port pins
for the network repository's package, and each script and patch that a recipe
names is there.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TREE = os.path.join(ROOT, "ports", "ports", "tree")


def variables(path):
    """A makefile's plain `NAME := value` lines, each expanded by those before it."""
    found = {}
    with open(path) as f:
        for line in f:
            m = re.match(r"(\w+)\s*:=\s*(.*?)\s*$", line)
            if m:
                found[m.group(1)] = re.sub(r"\$\((\w+)\)", lambda v: found.get(v.group(1), v.group(0)), m.group(2))
    return found


def main():
    names = sorted(os.listdir(TREE))
    for name in names:
        folder = os.path.join(TREE, name)
        recipe = {}
        with open(os.path.join(folder, "port")) as f:
            for line in f:
                key, colon, value = line.split("#", 1)[0].partition(":")
                if colon:
                    recipe.setdefault(key.strip(), []).append(value.strip())
        if recipe["name"] != [name]:
            sys.exit(f"test_ports_tree: FAIL {name}/port is called {recipe['name']}")
        pins = variables(os.path.join(ROOT, "ports", name, f"{name}.mk")).items()
        for ending, value in (("_VERSION", recipe["version"][0]), ("_URL", recipe["source"][0].split()[0]),
                              ("_SHA256", recipe["source"][0].split()[1])):
            pinned = [v for k, v in pins if k.endswith(ending)]
            if pinned != [value]:
                sys.exit(f"test_ports_tree: FAIL {name}: {value} in its recipe, {pinned} in ports/{name}/{name}.mk")
        for file in recipe.get("build", []) + recipe.get("test", []) + recipe.get("patch", []):
            if not os.path.isfile(os.path.join(folder, file)):
                sys.exit(f"test_ports_tree: FAIL {name} has no {file}")
    if not names:
        sys.exit("test_ports_tree: FAIL no port")
    print(f"test_ports_tree: PASS ({', '.join(names)})")


if __name__ == "__main__":
    main()
