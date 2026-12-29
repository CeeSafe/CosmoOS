# Security: API

Every function here is a pure computation: no allocation, no locks, no
sleeping, no I/O; safe in interrupt and panic context; the only cost is
CPU time. **ABI stability: internal** (kernel API). The on-disk formats
they implement (SHA-512, Ed25519, the key id derivation) are fixed by
their standards and by `scripts/modsign.py`, which must agree with them
byte for byte.

## `kernel/include/kernel/crypto.h`

### `void sha512_init(struct sha512_ctx *ctx)`, `void sha512_update(struct sha512_ctx *ctx, const void *data, size_t len)`, `void sha512_final(struct sha512_ctx *ctx, uint8_t out[64])`

Purpose: streaming SHA-512 (FIPS 180-4).
Inputs: a caller-owned context (state, byte count, a 128-byte block
buffer); any number of `update` calls with arbitrary lengths including
0; `final` writes the 64-byte digest and wipes the context.
Lifetime: the context is single-use after `final`; call `init` again
to reuse it. Messages up to 2^64 bytes.
Failure: none.

### `void sha512(const void *data, size_t len, uint8_t out[64])`

One-shot form of the above.

### `bool ed25519_verify(const uint8_t sig[64], const void *msg, size_t len, const uint8_t pub[32])`

Purpose: RFC 8032 Ed25519 (pure, no context, no pre-hash)
verification.
Inputs: the 64-byte signature `R || S`, the message, the 32-byte
public key.
Outputs: `true` only if `pub` decodes to a point with a canonical `y`,
`R` decodes likewise, `S < L`, and `[S]B == R + [SHA-512(R||pub||msg)
mod L]A` (checked by cross-multiplying projective coordinates, no
inversion). Everything else is `false`; there is no distinction between
"malformed" and "wrong".
Concurrency: reentrant; no shared state (all constants are `const`).
Timing: variable-time by design; every input is public. Cost under
QEMU TCG is a few milliseconds per call plus the hash of the message.
Verified against RFC 8032 section 7.1 vectors on the host
(`tests/host/test_crypto.c`).

## `kernel/sha1.h`, `kernel/aes.h` (generated from `kernel/security/sha1.cee`, `aes.cee`)

What WPA2 is built from (design.md, "What WPA2 is built from"), and for
nothing else: a new use takes BLAKE2b, SHA-512 or ChaCha20-Poly1305.
Checked against the standards' vectors on the host
(`tests/host/test_wpa_crypto.c`) and one of each in every debug boot (the
self-test `wpa-crypto`).

### `void sha1_init(struct sha1_state *)`, `sha1_update(s, data, n)`, `sha1_final(s, uint8_t out[20])`, `void sha1(uint8_t out[20], data, n)`

FIPS 180-4's SHA-1. `sha1_final` wipes the state.

### `void hmac_sha1_init(struct hmac_sha1_state *, key, keylen)`, `hmac_sha1_update(m, data, n)`, `hmac_sha1_final(m, uint8_t out[20])`, `void hmac_sha1(key, keylen, data, n, uint8_t out[20])`

RFC 2104's HMAC with SHA-1; a key longer than 64 bytes is hashed first.
`hmac_sha1_final` wipes the state.

### `void pbkdf2_hmac_sha1(password, password_len, salt, salt_len, uint32_t iterations, uint8_t *out, size_t outlen)`

RFC 8018's PBKDF2. A WPA2 network's key is 32 bytes from its passphrase,
its name as the salt and 4096 iterations: 16,384 compressions, a few
milliseconds.

### `void aes128_set_key(struct aes128_key *, const uint8_t key[16])`, `aes128_encrypt(k, uint8_t block[16])`, `aes128_decrypt(k, uint8_t block[16])`, `aes128_wipe(k)`

FIPS 197's AES-128, a block in place. Bit-sliced: no table and no branch
that the key or the data selects, so the same work for every input.

### `bool aes_ccm_seal(k, nonce, nonce_len, aad, aad_len, uint8_t *data, size_t n, uint8_t *tag, size_t tag_len)`, `bool aes_ccm_open(...)`

CCM (NIST SP 800-38C, RFC 3610) over `data` in place. `seal` writes the
tag; `open` returns true only if `tag` is the tag of `data` and `aad`,
compared in constant time, and leaves zeros otherwise. False with nothing
written for lengths CCM has no form for: a nonce of 7 to 13 bytes, a tag
of 4 to 16, even, associated data under 0xff00 bytes, a text whose length
the nonce leaves room to state. A nonce must never be used twice with one
key: the caller's rule (CCMP's packet number).

### `bool aes_key_wrap(k, plain, n, uint8_t *out)`, `bool aes_key_unwrap(k, wrapped, n, uint8_t *out)`

RFC 3394. `n` is a multiple of 8; `wrap` writes `n + 8` bytes, `unwrap`
`n - 8`, and returns false, with zeros written, when the bytes were not
wrapped with this key or were changed since.

## `kernel/include/kernel/keyring.h`

### `struct trusted_key { uint8_t id[8]; uint8_t pub[32]; const char *name; }`

One trusted Ed25519 public key. `id` is the first 8 bytes of SHA-512
over `pub`; `name` is the `.pub` file's basename (`dev` for the developer key).

### `const struct trusted_key *keyring_find(const uint8_t id[8])`

Linear scan of the generated table (`keyring_builtin[]`,
`keyring_builtin_count`, in `out/<arch>-<build>/gen/keyring_builtin.c`);
NULL if absent. The table is immutable after build.

### `unsigned keyring_count(void)`, `const struct trusted_key *keyring_entry(unsigned index)`

Count and the i-th key (NULL past the end); used for logging and the
`modsig` self-test.

### `void keyring_key_id(const uint8_t pub[32], uint8_t id[8])`

The id derivation shared with `scripts/modsign.py keyid` and
`scripts/gen-keyring.py`.

## Taint (`kernel/include/kernel/panic.h`, `kernel/core/panic.c`)

### `void kernel_taint(unsigned flag)`, `unsigned kernel_taint_flags(void)`

Purpose: record, once and for all, that the running kernel is not in
its pristine policy state. Flags: `TAINT_UNSIGNED_MODULE` (bit 0), set
by `module_load` when `CONFIG_MODULE_SIG_ENFORCE=0` let a module
without a valid trailer through. Atomic OR / atomic load; any context;
never cleared. The panic report prints `taint: 0x<flags> (unsigned
module loaded)` after the stack trace when nonzero.

## Key material

| File | Content | Trust |
|---|---|---|
| `$COSMO_KEYDIR/dev.pub` | 32-byte Ed25519 public key as 64 hex characters | compiled into kernels built on this machine (`SIGNING=dev`) |
| `$COSMO_KEYDIR/dev.key` | 32-byte seed as hex, mode 0600 | private to this machine; created by `scripts/devkey.sh`, never a repository file |
| `tools/keys/*.pub` | release public keys | compiled into every kernel (none yet) |

The repository contains no private key; `scripts/check-secrets.sh` fails
the build if one is tracked, or if a revoked public key (the leaked
`cosmo-dev` key of Phases 5-13) reappears. A release build names its
key and its ring explicitly (`SIGNING=release MODSIGN_KEY= KEYRING_PUBS=`).
Generate a pair with `scripts/modsign.py keygen`. See `tools/keys/README.md`.

## Access control and resource limits (`design.md`)

Credentials and the privilege predicate live in `kernel/cred.h`
(`docs/kernel/process/api.md`); permission checks in
`vfs_permission` (`docs/kernel-services/vfs/api.md`). Milestone 6 adds:

### `struct rlimits { uint64_t v[COSMO_RLIMIT_COUNT]; uint64_t nofile_max; }` (`kernel/rlimit.h`)
One value per `COSMO_RLIMIT_AS`, `MEM`, `NOFILE`, `NPROC`, `VMEM`;
`COSMO_RLIM_INFINITY` disables one. `nofile_max` is how far the process may
raise its own `NOFILE`. `rlimits_initial(out)` is what a kernel-created
process (init) starts with (design.md §2's table). `rlimits_apply(space,
rlim)` and `rlimits_apply_files(table, rlim)` hand the limits to the
structures that enforce them.

### `uint64_t process_nofile_max(void)`, `int process_set_nofile(uint64_t limit, uint64_t most)`
The open files' two values, for the Linux personality's soft and hard
limit. `-EINVAL` for a limit above its maximum; `-EPERM` for a maximum above
`HANDLE_TABLE_MAX`, or above the old one without privilege.

### `int process_getrlimit(unsigned resource, uint64_t *value)`, `int process_setrlimit(unsigned resource, uint64_t value)`
The calling process's limits. `-EINVAL` for an unknown resource or a
`NOFILE` value above `HANDLE_TABLE_MAX` (65,536); `-EPERM` for raising without
privilege. Setting `AS`/`MEM` calls `vm_space_set_limits`, `NOFILE`
writes `handles.limit`; `NPROC` and `VMEM` are read at spawn and at
`vm_create`.

### `unsigned process_count_uid(uint32_t ruid)`
Processes whose real uid is `ruid`, under the table lock (the `NPROC`
count).

### `bool process_log_permitted(void)`
True for a `PRIV_SYS_ADMIN` caller; otherwise one token from the process's
`sys_log` bucket (64, refilled at 16 per second), false when empty.

### `struct process_spawn_cred { uint32_t uid, gid; }`
Passed to `process_spawn` for `COSMO_SPAWN_SETCRED`; validated there
(`may_set_cred`) and applied by `process_create_from_elf` through
`process_spawn_attr.set_cred/uid/gid`.

## Signed programs (`design.md` §5b)

### `int programs_check(struct vnode *vn, const char *name, uint64_t *seen)` (`kernel/elf.h`)
Whether the regular file `vn` may run: 0, `-EACCES` when no list has it, `-ETXTBSY` when somebody
can write to it, or the read's errno. `*seen` is for `programs_same(vn, seen)`, which the caller asks once it has read the file.
0 at once with the setting off. Sleeps.

### `int programs_map(struct vnode *vn, uint32_t prot, uint32_t *maxprot, uint32_t *flags)`, `bool programs_link(struct vnode *vn, bool text, bool writes)` (`kernel/vmm.h`)
For `map_file`: the first before the mapping is made, the second as it is put on the file's
list, with the page cache's lock held; false means that the file changed in between.

### `/dev/programs` and `kernel.programs`
Written: a signed list ("Who brings them"). The sysctl reads `any`, or
`signed: N files known, M refused`.

## Not yet here

Capabilities, audit, sandboxing, namespaces: section 41 of the
constitution, scheduled with the container work. The module loader's
user-facing entry point (`sys_module_load`) waits for them, which is
why there is none in Phase 5.

## `kernel/include/kernel/random.h` (design.md §6)

Unlike the functions above these take a spinlock (`random`), and the
waits sleep. **ABI stability: internal**, except the four functions the
module ABI exports (`random_add_entropy`, `random_get_bytes`,
`random_u64`, `random_entropy_bits`), whose meaning M1 kept.

### `void random_add_entropy(const void *buf, size_t len, unsigned bits)`

Absorb `len` bytes into the input pool and credit `bits` (capped at 512).
Credit only what a source delivered and reported valid (S17). The input
never reaches the output key except through a reseed of at least 256
credited bits (S16); the reseed that first does so seeds the pool, logs
once and wakes the waiters. Any context.

### `void random_get_bytes(void *buf, size_t len)`, `uint64_t random_u64(void)`

Output; never blocks or fails, seeded or not. Ratchets the key after
every request (forward secrecy) and, once seeded, reseeds from the pool
(and a fresh CPU sample) at most every 60 s. Unseeded output is
predictable in principle: only may-be-early callers (design.md §6) may
use it without first asking `random_ready`. Any context.

### `bool random_ready(void)`

True once the pool is seeded; never false again. An acquire load: a draw
after it returns true is a draw from the seeded state. Any context.

### `int random_wait_ready(uint64_t timeout_ns)`

Sleep until seeded. 0; `-ETIMEDOUT` after `timeout_ns`
(`RANDOM_WAIT_FOREVER`: no bound); `-EINTR` when the calling process has
a deliverable signal or is being killed. Returns at once when seeded.
Thread context. `RANDOM_KEYGEN_WAIT_NS` (5 s) is the bound kernel key
generation uses.

### `void random_boot_wait(void)`

The boot's wait, called once by `kernel_main` after the boot modules
load: up to 5 s, then one `WARN` (S19).

## `kernel/include/arch/rng.h`

`arch_rng_init` probes the CPU (CPUID leaves 1 and 7; `ID_AA64ISAR0_EL1`);
`arch_rng_has_seed`/`arch_rng_has_random` report RDSEED/RNDRRS and
RDRAND/RNDR; `arch_rng_seed64`/`arch_rng_random64` make one attempt and
return the instruction's own success flag (CF; NZCV = 0000), storing the
value only on success. No locks; any context.
