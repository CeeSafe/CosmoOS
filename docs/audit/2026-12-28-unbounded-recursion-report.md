# Recursions that nothing bounded, 2026-12-28

Branch `stack/no-unbounded-recursion`, from main `9cd1bbec`. Backlog BLK-16 and NET-41.

## The defect

`ceesafec stack --kernel cosmoos` names every recursion whose depth is not stated. PR #787 stated nine; two had no bound to
state. A kernel thread's stack is 16 KiB.

- **`blk.cee`**: `bioComplete` drained the pending queue, and a waiting bio that the driver refused for good was completed
  with `bioComplete`: one level for each. The tool does not see a second way, through the driver's `submit`: virtio-blk
  without `VIRTIO_BLK_F_FLUSH`, and AHCI without a write cache, complete a flush there, and that completion drained too.
- **`tcp.cee`**: a segment that the interface found too long made the connection cut its data anew and send it from inside
  `sendBatch`, which met the same again if the MTU had fallen once more. `tcp_send` called itself after growing its buffer.
  That one ended, since the buffer at least doubles up to a limit, and most compilers make it a jump; nothing said so.

Measured on the host, with its sanitizers, from the first level to the last:

| | before | after |
|---|---|---|
| 199 waiting bios, each completed inside `submit` | 34,848 bytes | 0 |
| 199 waiting bios, each refused with `-EIO` | 22,176 bytes | 0 |
| a first flight of ten segments, the MTU 20 less after each | 18,656 bytes | 832 (what started each) |

In a debug kernel, where nothing is added by sanitizers, a waiting bio completed inside `submit` took 144 bytes on x86-64 and
128 on AArch64 (the probe below: 2,160 and 1,920 bytes for 15 of them); now it takes none.

## The decision

- A drain is on its device's `drains` while it works. One that starts in the same thread, or in the same interrupt, sets
  `again` on it and returns; the drain then goes round once more. A refusal in the submit that the completion came from is
  thereby tried again at once, where it had waited for the next completion.
- Not one drain for each device: a completion on another CPU would leave its work to a thread that may not be running.
  An interrupt over a drain drains for itself, for the same reason.
- A drain is inside `enter` and `leave` as a whole, no longer each round: its last look at `drains` has to be before an
  unregister returns. Each round looks at `gone`, and at `recovering` as before, so neither a removal nor a reset waits
  for the queue to empty.
- `sendBatch` puts what was cut anew into the batch it has just sent, and goes round. Each round's segments are shorter
  than the last's, so it ends. The rest of the first batch now leaves before the new segments and not after them.
- `@recursionDepth` was not an answer for either: it states a depth, and there was none.

## Tests

- `test_blk`: `blk_drain_depth_complete`, `blk_drain_depth_refuse` (the frame of the first and of the last waiting bio's
  `done` are at one address) and `blk_drain_again`. All three fail on the code before; without `again`, the last does.
- `test_tcp_link`: `tcp-link-mtu-falls`, which fails on the code before.
- `tools/unbounded-recursion-probe.py` runs those four, and a debug boot with a driver of its own that 16 flushes wait for.
  Fixed: the four pass, 0 bytes from the first bio to the last. `--old`: the four fail, 2,160 bytes on x86-64 and 1,920 on
  AArch64. All four runs passed.
- `test_blk`'s digest is recorded again, since the driver sees the waiting bios in another order. That this is the only
  difference: with a driver that neither completes nor fails a bio inside `submit`, 20,000 rounds give
  `0xb4c4e16c949845cf` before and after. `test_tcp`'s digest is unchanged.

## Validation

- `ceesafec stack` with the x86-64 kernel's flags: no recursion in `blk.cee` or `tcp.cee`. The deepest path from `tcp_send` is
  1,840 bytes (it was 2,608 for one round), from `tcp_input` 2,088 (2,904), from `bio_complete` 192 (168).
- `make test QEMU_SMP=4` on an Apple M1 host: passed for x86-64 (560 self-tests) and AArch64 (544).
- Host tests, on macOS: the 140 that build there passed, `test_blk`, `test_tcp` and `test_tcp_link` among them. The others
  need Linux's headers and were not run.
- Static analysis, with CI's compiler (Debian clang 19.1.7), of the two files only: `blk.c` has no finding. In `tcp.c` the
  reviewed finding of `shorten` is now one in `pmtuNotify` and one in `sendBatch`, which put the lookup's reference in its
  place; the code before gives the old baseline exactly. The baseline's entries for Apple's clang are as they were: that
  version was not at hand.
- The rest of the matrix ran in CI and not before the PR was opened: run 52358481609 on `f0ec4ab3`, green on both
  architectures. It has `make host-test`, `fuzz`, `analyze`, `test-smp1`, `test-smp2`, `test-chaos`,
  `test-harness-retry`, and the release build and boot.

## Gaps

- A bio's `done` that submits another bio, to a device that completes it at once, still nests; how deep is the submitter's
  to say. The layer's own (`BIO_PREFLUSH`, `BIO_FUA`) goes three deep.
- Nothing in the build runs `ceesafec stack`, so a new recursion is not refused.
