# TEST-35: the host tests run to the end again, 2026-12-19

`make host-test` stopped at `test_socket`'s link on main: `socket.cee`
calls `tcp_setopt` and `tcp_getopt` since `ea3a30c5` (sockopts,
2026-12-15), and `test_socket` links `socket.c` over stubs of TCP that had
neither. Every host test after it went unrun from then on, and two digests
had gone stale in the meantime without anything noticing.

## Scope and baseline

Branch `test35-socket-stubs` from main at `a5b22622` (#596). Tests only:
no kernel source changes.

## What changed

| Change | Where | How it was settled |
|---|---|---|
| Stubs for `tcp_setopt` and `tcp_getopt`, refusing every option with `ENOPROTOOPT` (no history sets one) | `tests/host/test_socket.c` | `test_socket` links |
| `SOCKET_DIGEST` recorded again | same | `46890969` (2026-12-15: shutdown and getpeername settle a finished non-blocking connect) moved it: its parent gives the recorded `0xc27cb34a9bd69c1d`, it and main with the stubs `0x76a3fcfb0029219b` |
| `BLKCTL_DIGEST` recorded again | `tests/host/test_blkctl.c` | `691a1bf0` (#582, 64 KiB a READ or WRITE) moved it to `0x8a811f01a576c63c`, and `c423d30b` (#588, 256 KiB, found with `git bisect`) to `0x761f0305569976f2` |

Each change that moved a digest was an intended behaviour change, named in
the digest's comment.

## Tests

On the mini (WSL Debian).

| Run | Result |
|---|---|
| All 101 host tests built and run one by one, with the stubs and the socket digest | 100 ok; `test_blkctl` failed its digest |
| `make host-test` at `cb67ff35` (this branch) | **PASS**, exit 0, no failure |
| `make host-test` on main, `a5b22622` | stops at `test_socket`'s link |

## Not done

- Nothing makes a stale digest loud when its test is not run: the PRs
  that moved these two were merged on self-tests, without `make host-test`
  run to its end. Running it before a merge that touches a host-tested
  source would have caught both.
