# Every program at a random address: the report (2026-12-24)

Branch `program-slide`. Backlog SEC-5: the kernel has moved a program's stack, heap and
mappings since roadmap M5, and the code of position-independent programs, but the system's
own programs were linked at 4 MiB: an attacker knew where all of their code was.

## What changed

- **Native programs** are static position-independent images, linked at 0
  (`userland/user.ld`). `crt0.S` adds the load address to each address in the program before
  anything else runs, then makes the constants that hold addresses read-only again.
- **BusyBox and every port** built with `ports/busybox/cc.in` (dropbear, OpenSSH, git, curl,
  nano, ceessh) link `-static-pie`; musl's `rcrt1.o` does the same work.
- The kernel needed nothing: it has loaded such images since milestone 10 (Linux's static
  PIEs), at 28 random bits.

The Linux personality's test programs stay at 4 MiB, so that a fixed address is still tried
in every boot. Packages built before this keep working as they are.

## Cost

x86-64, debug build, against the branch below:

| | Before | After |
|---|---|---|
| The 50 native programs | 12,439,936 bytes | 12,715,528 (+2.2%) |
| BusyBox | 632,720 | 634,440 |
| The boot archive | 25,468,416 | 25,556,992 (+0.35%) |

At each start a program adds its load address to its constants that hold addresses: 296 in
init, 485 in BusyBox. The pages that hold them are then the program's own, and no longer the
file's.

## Not done

- `cc` on the system links `-static` programs at a fixed address; its default, a dynamic
  program, is position-independent already.
- musl's static start code leaves its relocated constants writable, as it did.

## Tests

- `make test-security`, stage `aslr`: the native probe's load address must vary in 28 bits
  like a PIE's, and so must BusyBox's `cat` and the native one, by `/proc/self/maps`; a
  write to a relocated constant must end the program.
- Everything else in the boot runs on such programs. That found two things. The new `mprotect`
  before `main` killed every child of a process whose filter does not name it: the native
  personality's always-allowed set now has `mprotect` to `PROT_READ` alone, for the reason
  `set_tls` is in it, with `init --filter unseal` for what is allowed and what is not.
  And `thrtest` step 32 compared its own address with the headers' unmoved ones.
- A tree with objects from before failed to link, because make did not see that the flags had
  changed: objects now depend on their flags (`build/rules.mk`).
- `make reproducible` failed on GitHub: git's Makefile writes the directory that zlib was built
  in into every program as the place to look for shared libraries. A program at a fixed address
  has no section for that; one at any address has. `ports/git/git.mk` turns it off
  (`CC_LD_DYNPATH`), and no other package had one.

## Validation

- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (191.2 s) and ARM64 (235.1 s). ARM64's first run had missed `epoll-close-bench`'s 8 s by
  0.6 s while other builds ran beside it; in the run that passed it took 2.5 s.
- The seven files of the ports' repository, built twice as `make reproducible` does: the same.
- `make test-security`, stages `aslr` and `priv`: pass on x86-64.
- `make host-test`; `check-docs`; the C line count against `main` and v1.1.3: pass.
