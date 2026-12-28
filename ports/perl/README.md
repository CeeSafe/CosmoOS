# ports/perl

Perl: the `perl` package, `/usr/bin/perl`, its scripts (`prove`, `perldoc`,
`cpan`, `json_pp` and the rest) and the standard library in `/usr/lib/perl5`.
Many programs' builds run it, autoconf's and automake's own among them.

| Source | Version | SHA-256 |
|---|---|---|
| Perl | 5.40.2 (the `v5.40.2` tag of the project's GitHub repository) | `a3e4fade1e6ccbc4411d309d2f11bda5d87baa61c0d385e3c88e74894c3a2afb` |
| perl-cross | 1.6.2 (its release's archive) | `131f7496152ee32067dbac2bc9b44b2f582fc778140e545701b3b2faee782f1d` |

`scripts/fetch-pinned.py` fetches them as it does the others
(`ports/busybox/README.md`). GitHub makes the first archive from the tag; if
it ever makes other bytes from the same tag, the digest fails and the copy in
`pinned-sources` serves. The digests were taken from the files as fetched on
2026-12-24.

## The build (`perl.mk`)

Perl's own `Configure` runs the programs it compiles, so it cannot build for
another machine. perl-cross is a configure and makefiles laid over Perl's
source that can. It builds `miniperl` for the build host first, which makes
the library, and then the target's perl with BusyBox's `cc` wrapper: a static
program with every extension linked in.

Six things are this port's:

- musl names all locales at once as `C.UTF-8;C;C;C;C;C`, in its own order.
  perl-cross takes every C library for glibc, and perl then stops at the first
  `setlocale`. The configuration says how musl does it.
- The `re` extension (`use re 'debug'`) is a second copy of the regular
  expression compiler, partly under the same names. In one static program the
  two would be mixed, so the extension is made one object that shows only its
  entry.
- A linked-in extension's own modules (`POSIX.pm`, `List/Util.pm`) go into the
  library: perl-cross's rule for one makes only its archive.
- The eight extensions inside `Encode` are linked in: without them a program
  has UTF-8, Latin 1 and cp1252 and no other encoding, UTF-16 included.
- `DynaLoader` is linked in with the loader that loads nothing (`dl_none.xs`).
  Modules look for its entry to tell a perl from `miniperl`, and `re` does
  without its extension where it is missing.
- perl-cross's patches go on with `git apply`; the CI image has no `patch`.

Left out:

- What a static program cannot do: loading extensions, so a module from CPAN
  has to be pure Perl; and the headers for building them.
- `DB_File`, `GDBM_File`, `NDBM_File` and `ODBM_File`, whose libraries are not
  here. `SDBM_File` is.
- The manual (11 MiB), but for the page that `use diagnostics` reads.
  `perldoc` shows the documentation that modules carry themselves.

`stage.py` takes the package's files from what `make install` puts down, and
has perl's record of its own build name `cc` and `ar`, the system's, in place
of the build machine's.

## Tests

`make SELFTEST=0 test-ports`, step l (`tests/perlport/check.pl`).
Perl's own tests, run on the build host with the x86-64 program from its build
directory (`cd t && ln -s ../perl perl && PERL_CORE=1 ./perl -I../lib harness
TESTS`, 2026-12-24):

| Tests | Files | Checks | Failed |
|---|---|---|---|
| The core: `base comp cmd io op re uni mro class lib` | 507 | 564,519 | 0 |
| The library: `../lib ../ext ../dist ../cpan` | 1,722 | 232,252 | 2, and `DB_File`'s 4 files |

The two are `locale.t` 451, because musl takes any name for a locale, and
`perl5db.t` 123, which asks the host's `man`. Left out are the tests of the
extensions for VMS and Windows, and `XS-APItest`, which is only built for its
own tests.
