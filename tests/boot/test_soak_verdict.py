#!/usr/bin/env python3
"""soak_test.py's verdict on what the rounds kept, by numbers made up here
(docs/userland/testing.md, "test-soak"): run by `make host-test`."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from soak_test import SLACK_PAGES, WARM_UP, kept  # noqa: E402

WARM = [9000, 14000, 15000]   # caches filling


def main():
    n = 90
    noise = [(i * 7919) % 400 for i in range(n)]
    calm = WARM + [15000 + x for x in noise]
    procs = [11] * len(calm)
    bad = []

    def expect(what, got, want):
        if (got is not None) != want:
            bad.append(f"{what}: {got!r}")

    assert len(WARM) == WARM_UP
    expect("noise of 400 pages", kept(calm, procs), False)
    expect("a page less each round", kept(WARM + [15000 - i for i in range(n)], procs), False)
    # 20 pages a round under the same noise; and one a round, which 90 rounds are too few to show.
    expect("20 pages a round", kept(WARM + [15000 + 20 * i + x for i, x in enumerate(noise)], procs), True)
    expect("a page a round", kept(WARM + [15000 + i + x for i, x in enumerate(noise)], procs), False)
    # A step up once, past the slack, and one within it.
    expect("a step", kept(WARM + [15000 + (SLACK_PAGES + 401 if i > 45 else 0) + x for i, x in enumerate(noise)], procs), True)
    expect("a small step", kept(WARM + [15000 + (SLACK_PAGES // 2 if i > 45 else 0) for i in range(n)], procs), False)
    expect("a process left", kept(calm, procs[:-1] + [12]), True)
    expect("a process fewer", kept(calm, [12] + procs[1:]), False)
    expect("too few rounds to compare", kept(WARM + [15000, 15001], [11] * 5), False)
    for b in bad:
        print(f"test_soak_verdict: FAIL {b}")
    print(f"test_soak_verdict: {'FAIL' if bad else 'PASS'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
