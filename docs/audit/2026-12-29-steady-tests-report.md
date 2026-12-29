# Four tests made steady

2026-12-29, branch `steady-tests`.

## What was seen

Main's runs of 2026-12-28 and 2026-12-29 failed four jobs in four places, on changes that had passed the
same jobs as pull requests. In each the system had done what the test asks for, and the test had not seen it. The jobs
and their words are in `docs/testing/flakes.md`, "Four tests that failed main's runs".

## What was wrong, and what is done

**A line cut in two** (`test-snapshot`, `test-upgrade`). A program writes a line in several pieces if it
likes, and a line of the kernel's log can fall between two of them, from another CPU. `need` looked for a
pattern in the text as it came. It looks in the text as it came first, and then in the text with each such line
whole (`mended`): what stands before a log line, joined to what follows the log lines. Nothing is added
or taken away, so what a program did not write is still not found.

**A port taken in between** (`test-guard`). `free_port` asked the system for a port, closed it, and QEMU opened
it a moment later. The system gives those ports to every connection that names none. `free_port` picks one
between 20000 and 31999 now, where the system gives out none (32768 up on Linux, 49152 on macOS), looks
whether it is free for TCP and for UDP, and never gives the same one twice. `net_login_test.py` had a
copy of the function and uses this one.

**A sound measured too exactly** (`test-sound`, part d). A tone of a second plays on the left, and one of
half a second begins and ends on the right meanwhile. The recording is measured in pieces of 20 ms, and
the first tone's length was the sum of three parts. The piece in which the second tone begins or ends
measures on the right as some other tone (1500 Hz, mostly), was taken for a sound of its own, and left out. The first tone
is measured on the left alone now, where nothing happens at that moment, and must be one unbroken sound. The limit
of 45 ms is the same.

The player in the background said how much it had copied when it ended, and these words could fall into the prompt that
the test waits for; that happened here once, on a busy machine. It is quiet now.

**A key pressed too early** (`test-desktop-host`), a fifth one, which failed this unit's own pull request. The check of
a Linux program's window starts a second program, waits until that says "shown", and presses V. The program says
so when it has asked for its window. The desktop reads a test's keys before what the programs have asked,
so on a busy machine V went to the first window. The program says "keys" now when it is given the
keyboard, and the test waits for that, there and when the second program has ended. The second program's words come to
the desktop a fifth of a second late in the check from now on, so what is done too early fails every time.

**Another thread on the CPU** (`lockup-sample`), a sixth, in the same run. The test keeps a thread turning on another
CPU, samples that CPU and wants to see the thread on its stack. The block layer's thread for late requests is of the
same priority, had woken there, and had the CPU in the moment of the sample. The sample names it,
rightly. The test samples again when what it gets isn't its thread, up to nine times, as it already did for a
CPU that didn't answer in time. What it checks at the end is what it checked before.

## Tests

`tests/boot/test_boot_reads.py`, in `make host-test`:

- the two texts from CI are read right; a line that isn't there is still missed; a text with no
  cut line stays as it is;
- 200 ports, none twice, all below the system's own; one that is taken for TCP or for UDP is not given;
- the first tone is a second long wherever the second one begins and ends, in 36 recordings, and the sum of the
  parts is outside the limit in 15 of them; a gap of 20 ms makes two sounds of it.

`tools/steady-tests-probe.py` shows each failure again, and that it is gone:

- a program writes half a line, the kernel says that another program starts, and the rest of the line comes;
- a hundred ports, against the range that the system gives to any connection;
- `test-sound`'s own lines on the 36 recordings.

With `--old` the line isn't found, all hundred ports are the system's, and 15 of the 36 whole sounds are "heard for
0.94 s, not 1.0 s", the words of the job that failed.

`tools/window-keys-probe.py` does the same for the fifth: with `--old` the first window gets the key, every time.

`tools/lockup-passer-probe.py` puts a thread on the spinner's CPU that has it until the first sample is over. With `--old`
the test fails at the line that failed in CI; without, it passes.

## Validation

- `tools/lockup-passer-probe.py` and `tools/window-keys-probe.py`, with and without `--old`: PASS, the first on both
  architectures, the second on x86-64, where it was written. `tools/lockup-interrupted-probe.py apply --force`, the
  older probe of the same test: `lockup-sample` ok.
- The two suites below ran again with the change to `lockup-sample`: PASS.
- `test-desktop-host`'s check `window`: failed once in 360 runs before, six at a time on four CPUs; passed 360 of 360
  after.
- `make host-test`: PASS.
- `make test-guard` (debug), `test-sound` and `test-snapshot` (release) on x86-64: PASS.
- `make test` (debug, four CPUs) on x86-64 and AArch64: PASS. Both ran side by side on a slow machine, with the
  boots' time limits doubled for these runs alone; no limit in the tree is changed.
- `test-sound` (release) on AArch64: PASS.
- `tools/steady-tests-probe.py`, with and without `--old`, on both architectures: PASS.
- 75 plays of the two sounds, 50 of them on a busy machine: the first was 0.98 or 1.00 s long each time, and the
  sum of its parts once 0.94 s.
- `test-upgrade` and `test-net-login` need more of the internet than the machine that this was written on has. The
  pull request's checks run them.

## Limits

Other tests search a machine's text by themselves, without `need`, and a cut line can still fail them. A prompt
that comes after an unfinished line is still not seen.
