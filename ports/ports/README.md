# ports/ports

The recipes that CosmoOS builds packages from itself, the `ports` package:
`pkg install ports` puts them under `/usr/share/ports`, and `pkg build NAME`
makes the package (`docs/pkg/design.md`, "Built on the system").

| Port | What | Source |
|---|---|---|
| `hello`, `fortunes`, `fortune`, `libdemo` | the first ports of this directory, which `make ports` builds too | in the port |
| `zlib` | the library, static, and its headers, for programs built on the system | zlib.net, as `ports/zlib/zlib.mk` pins it |
| `sqlite` | the `sqlite3` command | GitHub's archive of the release, as `ports/sqlite/sqlite.mk` pins it |

Those with a source archive are in `tree/`: `ports.mk` puts them together
with the others. Their versions and SHA-256 are the ones in the makefiles of
the same ports, which the network repository's packages are built by;
`tests/host/test_ports_tree.py` compares the two.

A port that needs a library builds against the package of it: `needs: make`,
`depends: zlib >= 1.4`. The compiler is the system's, `cc` (TinyCC: C, without
C++), so not every program can be built this way.

## Tests

`make SELFTEST=0 test-ports`, step p (`docs/pkg/testing.md`): `hello`, the
fortunes, `libdemo` and `zlib` on an installed system. `sqlite` takes about as
long as the rest of that step and is not in it.
