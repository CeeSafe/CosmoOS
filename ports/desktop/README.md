# ports/desktop

The desktop (`desktop/`, [docs/desktop](../../docs/desktop/design.md)) as the package `desktop`: `pkg install
desktop`, then `cosmo-desktop` on the machine's console. No image has it.

| Source | Version | SHA-256 |
|---|---|---|
| The desktop and its programs | this tree's `desktop/` | |
| CeeUI (https://github.com/CeeSafe/CeeUI, MIT) | the commit `CEEUI_COMMIT` | `CEEUI_SHA256` in `desktop.mk` |
| Inter (https://github.com/rsms/inter, SIL OFL 1.1) | 4.1, the variable font | `INTER_SHA256` |
| JetBrains Mono (https://github.com/JetBrains/JetBrainsMono, SIL OFL 1.1) | 2.304, the variable font | `JBMONO_SHA256` |

The archives are fetched from GitHub, then from this repository's
[`pinned-sources`](https://github.com/CeeSafe/CosmoOS/releases/tag/pinned-sources) release, where adding them is the
owner's.

## The build (`desktop.mk`)

`make desktop` has the pinned `ceesafec` make the programs' C once, in `out/desktop/c/`, and builds it for the
architecture (`scripts/desktop-c.py`, which two builds may run at the same time), static against the BusyBox port's musl sysroot and compiler-rt builtins, through its `cc` wrapper, with the C
flags that `ceesafec` gives. A `make dist` tree carries that C in `desktop/c/` and needs no `ceesafec`; `make
reproducible` compares the two. CeeUI is unpacked into `out/desktop/`, which the packages of `desktop/` name by a relative
path.

`make server-ports` packs it with the other ports. `make test-desktop` packs it into a repository of its own and tests it
in CosmoOS; `make test-desktop-host` tests its programs on the build computer
([testing](../../docs/desktop/testing.md)).

## The package

- `/usr/bin/cosmo-desktop`, `cosmo-terminal`, `cosmo-files`, `cosmo-settings`;
- `/usr/bin/linux-run`, which runs programs of a Linux distribution unpacked in a folder, and offers them in the launcher;
- `/usr/share/applications/*.desktop`: what the dock and the launcher offer;
- `/usr/share/fonts/cosmo/`: the two typefaces with their licences;
- `/usr/share/doc/desktop/`: CeeUI's licence and notices.
