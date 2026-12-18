# Private TMPDIR / XDG initialization — 0.1.2

## Scope and behavior

`src/gui/harmony_storage.c` now prepares the private temporary and XDG directories,
and provides `gui_harmony_configure_environment()`. `harmony.c::configure()` calls
the environment helper after successful storage preparation and before SDL starts
the application threads. `gui_harmony_prepare_storage()` still does not change
the environment, create logs, or rotate existing logs.

For `root = context.filesDir + "/.scarletnx"`, the application process uses:

| Variable | Value |
| --- | --- |
| `HOME` | `context.filesDir`, with trailing slashes normalized |
| `TMPDIR` | `root/tmp` |
| `XDG_DATA_HOME` | `root/xdg/data` |
| `XDG_CONFIG_HOME` | `root/xdg/config` |
| `XDG_STATE_HOME` | `root/xdg/state` |
| `XDG_CACHE_HOME` | `root/xdg/cache` |

Inherited public values are replaced. Each private directory component is created
with mode `0700` and opened using `O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC`. Existing
ordinary files or symlinks at required directory positions cause an explicit
failure; existing data and logs are preserved.

All target values are validated before any environment mutation. Existing values
are copied before setting new values. A `setenv()` failure reports the variable,
operation, and numeric errno, and attempts to restore earlier values. A restoration
failure is also reported; the original errno remains the primary error. The caller
must stop initialization on either failure. Rollback is best effort, not an atomic
process-environment transaction. Diagnostics do not print inherited values.

## Verification and limits

- The real storage/environment implementation passed **239 host checks** under
  ASan and UBSan in the recorded environment. Tests cover inherited public path
  replacement, preparation without environment changes, exact private path values,
  trailing slash normalization, invalid/mismatched/overlong paths, preserved files
  and logs, and ordinary-file/symlink conflicts at every new directory level.
- Environment mutations and fault injection run only in a forked test child.
  Parent environment values are checked unchanged; the host shell's `HOME` was
  not modified.
- Injected `setenv(XDG_STATE_HOME)` failure (`ENOMEM`) verifies rollback of both
  previously set and absent variables. An additional injected `unsetenv(TMPDIR)`
  failure (`EACCES`) verifies that a rollback failure is reported explicitly and
  does not replace the original error. Retry after removing injection succeeds.
- The source compiled and linked as an aarch64 shared library against the actual
  OHOS SDK 26, with `-Wl,--no-undefined` and warnings treated as errors.
- These are host tests with synthetic files plus SDK compilation/linking, not a
  phone execution or game compatibility result. LeakSanitizer was disabled for
  the ptrace/container environment (`ASAN_OPTIONS=detect_leaks=0`); no leak-scan
  result is claimed. Startup is stopped on reported failures; the tests do not
  claim that every possible filesystem or allocation failure was injected.

## Archived evidence

- `storage-env-summary-0.1.2.json`: exact test output, SDK command and result,
  source hashes, and validation limits.
- `storage-env-tests-0.1.2.txt`: recorded host test output.
- `import-commit-test-summary-0.1.2.json`: the separately frozen importer fix and
  its no-overwrite, cleanup, concurrency, and failure-injection coverage.
- `import-baseline-0.1.2.txt`: baseline `linkat` EACCES reproduction, 10 checks.
- `import-fixed-0.1.2.txt`: fixed importer host run, 88 checks.

Only small reports and synthetic test output are archived here. Test executables,
probe shared libraries, private keys, and original user log files are excluded.
