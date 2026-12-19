# BUILD-10: a release run's package-repository job gets the release key, 2026-12-19

Every release run since v1.1.0-rc2 failed its last job, "package
repository and release index / publish the package repository", at
`release-key: KEY is empty or not hex`: v1.1.0-rc2 and v1.1.0
(43386772777, 43411375903), v1.1.1-rc1 and v1.1.1 (43616661364,
43620685693), v1.1.2-rc1, -rc2 and v1.1.2 (44814752704, 44900865987,
44905658329). Each release's index was published afterwards by a
dispatch of `repository.yml`, whose runs read the key.

## Cause

BUILD-2 (#463, `c354ee35`) moved `COSMOOS_RELEASE_KEY` from the
repository to the `release` environment. It also removed the caller's
`secrets: COSMOOS_RELEASE_KEY: ...` from `release.yml`'s `repository`
job, on the reading that the called job, which names
`environment: release`, reads the environment's secret itself. The
failing job's log shows the environment was taken (its deployment is in
the `release` environment's list for each tag) and `KEY:` empty: a called
workflow handed no secrets by its caller read none. The dispatched and
scheduled runs, not called, read it; v1.0.14, before BUILD-2, read it as
handed.

## What changed

| Change | Where |
|---|---|
| The `repository` job hands the called workflow `secrets: inherit` | `.github/workflows/release.yml` |
| The note on how the called workflow gets its key | `.github/workflows/repository.yml` |

`inherit` hands the called workflow the secrets the caller can read; the
called file is the same tag's `repository.yml`, and the environment's
deployment rules (main, `v*`) and required reviewer still gate the key.

## Tests

None can run before a release: the environment admits a run from main or
a `v*` tag only, and each waits for the owner. Both files parse as YAML.
The next release run is the test: its last job must pass `release-key`
and publish the index without a dispatch. If it does not, the dispatch
stays the way to publish, and this line is reopened.

## Not done

- The v1.1.3 runs (44985914404, 44999044379) were cancelled, not failed;
  not looked at.
