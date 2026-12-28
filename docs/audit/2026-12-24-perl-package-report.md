# Perl as a package: the report (2026-12-24)

Branch `perl-package`. With `make`, `cc` and `pkg build` on the system, the next thing that
sources ask for is Perl: autoconf, automake and OpenSSL's configuration are written in it.

## What changed

- `ports/perl` builds Perl 5.40.2 for both architectures with perl-cross
  ([its page](../../ports/perl/README.md)), as a static program with every extension in it.
- The `perl` package: the interpreter, its scripts and the standard library.

## What its own tests found

The first build passed Perl's core tests and a check of the port's own, and was still short of
much: perl-cross's static builds are little used. Perl's library tests showed it.

- No `.pm` of a linked-in extension was in the library, so not even `POSIX` loaded.
- `Encode` had UTF-8, Latin 1 and cp1252 alone: UTF-16 was an unknown encoding.
- `use re 'debug'` and `re`'s functions ended the program: `re` took it for `miniperl`.

And before that, musl's form of `setlocale(LC_ALL)` stopped every program at its start, and the
two copies of the regular expression compiler could not be linked into one program
([the port's page](../../ports/perl/README.md)).

## Tests

- Perl's own, on the build host: 507 files of its core and 1,722 of its library, 796,771
  checks; two fail, for musl's `setlocale` and the host's `man`, and four files want `DB_File`.
- `make SELFTEST=0 test-ports`, step l: `tests/perlport/check.pl`, and `prove`.

- Whole boots with four CPUs under QEMU: x86-64 225.9 s, ARM64 293.7 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-ports` on both architectures.
- The analyser has nothing new to say on either architecture.

## Review

GitHub's reviewer found two faults, both right: `sed -i` without a suffix is GNU's alone, so
the port did not build on a Mac; and a second build as an ordinary user stopped at the first
one's read-only files. Each build starts with empty directories now, as the other ports' do.

## Not done

- Extensions that are not in the program cannot be loaded, as with Python: it is static.
- The manual is not in the package.
