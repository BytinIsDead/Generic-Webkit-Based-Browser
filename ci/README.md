# CI: GitHub-hosted builds (plus optional SSH + `screen` hosts)

`.github/workflows/build.yml` builds the active Unix-like (WPE WebKit 2.54 + Xlib/cairo, compiled in a
Debian sid container), Windows and Android targets directly on GitHub-hosted runners (the macOS
and iOS jobs are temporarily disabled). `.github/workflows/unix.yml` runs the same Unix compile
check on `freebuff/**` feature branches. No SSH
key, host variable or self-hosted runner is needed.
`.github/workflows/build-webkit-runners.yml` runs the long WebKit-from-source targets
(`windows-wincairo`, `android-wpe`) on GitHub-hosted runners as well.

The SSH + `screen` flow below is still available for your own long-running build hosts
(`ci/scripts/*.sh` and `ci/platforms/*.sh`). `screen` remains mandatory there for every
step over 30 minutes. See [`runner-setup.md`](runner-setup.md) if you want to use it.

## Flow

```
 trigger (GitHub Actions / ci/scripts/trigger.sh / manual)
    │
    ▼
 ci/scripts/remote-build.sh <host> <platform> [--ref <ref>] [--timeout <sec>]
    │  ssh <host>
    │    1. check screen/bash, create <workdir>/{src,logs,artifacts/<platform>}
    │    2. sync source (git archive of the ref) → <workdir>/src
    │    3. screen -dmS webkit-build-<platform>-<run-id> \
    │           bash -c 'bash ci/scripts/screen-run.sh <run-id> <workdir> bash ci/platforms/<platform>.sh'
    │  prints: platform=, run_id=, screen_session=, remote_log=, workdir=, ref=
    ▼
 ci/scripts/poll-build.sh <host> <workdir> <run-id> [--interval 15] [--timeout 21600]
    │  ssh <host> every interval:
    │    • stream new bytes of <workdir>/logs/<run-id>.log
    │    • check <workdir>/logs/<run-id>.done  → "EXIT=<code>" + "FINISHED=<iso>"
    │    • if the marker is missing and no screen session is alive → exit 13
    │  exits with the remote build's exit code (or 124 on timeout)
    ▼
 ci/scripts/fetch-artifacts.sh <host> <workdir> <platform> [--out artifacts/<platform>]
       rsync (or tar over ssh) of <workdir>/artifacts/<platform>/ → ./artifacts/<platform>/
```

On the build host, `ci/scripts/screen-run.sh` (executed inside `screen`) redirects the
build output to `<workdir>/logs/<run-id>.log` and, via an `EXIT` trap, always writes the
completion markers `<run-id>.done` (`EXIT=<code>`, `FINISHED=<timestamp>`) and
`<run-id>.exit` — also when the build fails.

## Files

| Path | Purpose |
| --- | --- |
| `ci/scripts/lib.sh` | shared helpers (`remote_ssh`, run id, screen name, common args) |
| `ci/scripts/remote-build.sh` | sync source + start the detached `screen` build |
| `ci/scripts/poll-build.sh` | wait for the `.done` marker, stream the log, return the exit code |
| `ci/scripts/fetch-artifacts.sh` | copy artifacts back to the local machine |
| `ci/scripts/screen-run.sh` | runs inside `screen`; tees log and writes `.done`/`.exit` markers |
| `ci/scripts/trigger.sh` | convenience one-shot: remote-build + poll + fetch |
| `ci/scripts/list-screens.sh` | list `webkit-build*` screen sessions on a host |
| `ci/scripts/attach.sh` | attach to a screen session or `tail -f` its remote log |
| `ci/unix-container.sh` | Debian sid container: install WPE WebKit 2.54 + X11/cairo/EGL dev packages, build Unix port, run core tests |
| `ci/platforms/unix.sh` | Unix-like host: CMake build (WPE + X11/cairo) + tests + Unix source tarball |
| `ci/platforms/macos.sh` | CMake / Xcode build + `.app` zip (+ dmg when available) |
| `ci/platforms/windows.sh` | build Release WebKit WinCairo from source (content extensions, Skia, JIT tiers and production ThinLTO on) + SDL3 browser (SDL 3.4.22 fetched and linked statically) + stripped Windows package (runtime, VC++ runtime DLLs bundled, no debug symbols/test tools) |
| `ci/platforms/windows.ps1` | native PowerShell variant of the Windows build |
| `ci/reset-webkit-build-cache.sh` | shared helper: clears a cached WinCairo build tree whose `DEVELOPER_MODE` differs from the requested one (keeps `vcpkg_installed`) |
| `ci/platforms/android.sh` | `gradlew assemble<Debug|Release>` (Release by default) + APK copy |
| `ci/platforms/ios.sh` | `xcodebuild archive`/export IPA, or simulator build without signing |
| `.github/workflows/build.yml` | hosted builds for unix (Debian sid container), windows, android (macOS and iOS jobs temporarily disabled; local platform scripts remain) |
| `.github/workflows/unix.yml` | fast Unix port compile + core tests on `freebuff/**` branches |
| `.github/workflows/release.yml` | publishes a GitHub Release with the run's artifacts after a green `Build` run for a push to `main` |
| `.github/workflows/build-webkit-runners.yml` | hosted WebKit-from-source builds (hours) |
| `.github/workflows/update-webkit-runtime.yml` | daily check of upstream WebKit `main`; rebuilds the Windows WinCairo runtime incrementally and publishes release `gwb-runtime-<sha12>` (only the Windows runtime, never marked latest) |

## Environment variables

| Variable | Default | Used by |
| --- | --- | --- |
| `REMOTE_USER` | `builder` | all ssh scripts |
| `REMOTE_WORKDIR` | `/srv/webkit-browser` | remote-build, poll, fetch |
| `REMOTE_SSH_PORT` | `22` | all ssh scripts |
| `REMOTE_SSH_KEY` | (ssh default) | all ssh scripts |
| `SSH_CONNECT_TIMEOUT` | `20` | lib.sh |
| `GIT_REF` | current branch | remote-build (`--ref` overrides) |
| `BUILD_TIMEOUT` | `21600` (6 h) | remote-build/poll |
| `POLL_INTERVAL` | `15` | poll-build |
| `BUILD_CMD` | (unset) | remote-build: run this command instead of the platform script |
| `BUILD_TYPE` | `Release` (all platforms; CI never builds Debug) | `ci/platforms/*` |
| `BUILD_ARGS` | (unset) | `ci/platforms/*` (extra cmake/gradle/xcodebuild args) |
| `JOBS` | CPU count | `ci/platforms/*` |
| `SKIP_WEBKIT_BUILD` | `0` | `windows.sh`/`windows.ps1`: reuse existing WinCairo build without updating WebKit |
| `WEBKIT_SRC`, `WEBKIT_BUILD_DIR`, `WEBKIT_LIBRARIES` | under `<workdir>` | Windows WinCairo build |
| `WEBKIT_REF`, `WEBKIT_SHA` | `main`, (unset) | `windows.sh`/`windows.ps1`: upstream WebKit revision fetched into the checkout with git |
| `IOS_TEAM_ID`, `IOS_PROVISIONING_PROFILE`, `IOS_EXPORT_METHOD` | (unset → simulator build) | `ios.sh` |
| `ANDROID_HOME` | `~/Android/Sdk` | `android.sh` |

## Incremental Windows builds and caching

The Windows build reuses its WebKit checkout and `WebKitBuild/Release` between runs:

* `ci/platforms/windows.sh` (and `ci/platforms/windows.ps1`) fetches the requested upstream
  revision into the existing checkout with `git fetch --depth 1` + `git reset --hard
  FETCH_HEAD` (a depth-1 clone cannot use `git pull --ff-only`), applies the one-line
  upstream compatibility fixes for `ENABLE_CONTENT_EXTENSIONS` when needed (8-bit `asBytes`
  compile fix and a WinCairo `defaultStorePath` link fix), and runs
  `build-webkit` only when the checkout, flags or patch state changed since the last
  successful build. The marker is `WebKitBuild/Release/.gwb-webkit-build-id`.
  `windows.ps1` defaults to the same build arguments as CI (`--release` with the API/layout
  test tools off, `ENABLE_CONTENT_EXTENSIONS=ON`, all JavaScriptCore JIT tiers forced on,
  `USE_SKIA=ON`, `DEVELOPER_MODE=OFF`, `LTO_MODE=thin` and `/opt:lldltojobs=2` in the three
  `CMAKE_*_LINKER_FLAGS`); set `WEBKIT_ARGS` to override them. Changing the flags changes the
  build marker, so `build-webkit` reconfigures and rebuilds the WebKit tree (the switch to
  production ThinLTO triggers a full WebKit rebuild). Upstream `WebKitCommon.cmake` refuses to
  change identity variables (such as `DEVELOPER_MODE`) in an existing build directory, so the
  scripts check `.webkit-config-stamp` (and `CMakeCache.txt`) and delete the contents of the
  build directory except `vcpkg_installed` before reconfiguring a cached tree with a different
  `DEVELOPER_MODE`; the checkout and vcpkg packages stay. `ci/platforms/windows.sh` and the
  standalone WebKit workflow use the shared `ci/reset-webkit-build-cache.sh` helper for this;
  `ci/platforms/windows.ps1` has the same logic inline. The CI
  build steps set
  `WEBKIT_NINJA_LINK_MAX=1` so only one target links at a time on the 16 GB runner.
* The Build workflow caches the checkout and Release tree with
  `restore-keys: wincairo-v3-<os>-`. Cache keys include a hash of `ci/platforms/windows.sh` and
  `ci/reset-webkit-build-cache.sh` (`wincairo-v3-<os>-<script hash>-<commit>-done`), so a flag
  change misses the exact key and saves its rebuilt tree; restore-keys still restore the newest
  cache by prefix (any commit/flags), update it with git and rebuild incrementally from the
  files already compiled.
  A failed job saves its partial tree as `...-<script hash>-<commit>-wip-<run_id>`. A retry that
  completes a partially cached commit saves the finished tree as `-done`, so its progress is
  persisted.
* The daily `update-webkit-runtime.yml` workflow shares the same `wincairo-v3-<os>-` cache
  prefix and the same `ci/platforms/windows.sh` build path. It skips the build when release
  `gwb-runtime-<sha12>` for the current upstream commit already exists; when upstream moved it
  updates the cached checkout with git, rebuilds incrementally, repackages the Windows browser
  with the updated runtime and saves the new `-done` cache entry. Only the Windows runtime is
  updated by that workflow; the `Release` workflow still publishes normal browser builds.
* The standalone `build-webkit-runners.yml` workflow uses its own cache prefix
  (`wincairo-plain-v3-...`) because it builds WinCairo without content extensions; it
  must not replace the content-extension-enabled cache used by the browser build. Its build
  step applies the same CMake cache reset when the cached tree has a different
  `DEVELOPER_MODE`.

## Compiled-browser build caching

The browser's own C++ and Kotlin sources are cached separately from the WebKit tree, so a
clean checkout does not compile and package unchanged code again:

* **Windows (`build.yml`, `update-webkit-runtime.yml`):** `mozilla-actions/sccache-action`
  installs `sccache` and stores compiled objects in the GitHub Actions cache backend
  (`SCCACHE_GHA_ENABLED=true`, shared by both workflows). The build step sets
  `CMAKE_GENERATOR=Ninja`; `ci/platforms/windows.sh` loads the MSVC environment before the
  browser build when the WebKit step was skipped (restored up-to-date cache). CMake's
  `WB_COMPILER_CACHE` option (`ON` by default) then sets
  `CMAKE_CXX_COMPILER_LAUNCHER=sccache` for `browser_core`, `browser_engine`,
  `webkit-browser` and `core_tests` only. The Visual Studio generator ignores
  `CMAKE_CXX_COMPILER_LAUNCHER`, so CI requests Ninja; MSVC `/GL` and `/LTCG` stay enabled,
  and sccache caches the per-file objects while the linker does the whole-program code
  generation. The WebKit WinCairo tree is not recompiled and its cache is unchanged.
* **Unix (`build.yml`, `unix.yml`):** the Debian sid container installs `ccache`; the workflow
  mounts `${RUNNER_TEMP}/gwb-unix-ccache` at `/ccache` (`CCACHE_DIR=/ccache`,
  `CCACHE_COMPRESS=true`, `CCACHE_MAXSIZE=300M`) and saves it with `actions/cache` under
  `gwb-unix-ccache-v1-<os>-<build script hash>-<commit>-done` (failed runs save
  `-wip-<run_id>`) with `restore-keys: gwb-unix-ccache-v1-<os>-`, so the newest cache from any
  commit is reused. CMake detects `ccache` and uses it as the compiler launcher.
* **Android (`build.yml`):** `gradle/actions/setup-gradle@v4` already caches the Gradle user
  home (dependencies, wrapper and `caches/build-cache-1`); `android/gradle.properties`
  enables `org.gradle.caching=true`, so task outputs of a clean checkout come from the local
  Gradle build cache.
* **Local builds:** `scripts/build-unix.sh` (`build-unix`) and `scripts/build-windows.ps1`
  (`build-cmake`) keep their build directory between runs. CMake uses `ccache`/`sccache` from
  `PATH` automatically for Makefile/Ninja builds (`-DWB_COMPILER_CACHE=OFF` disables it). On
  Windows the Visual Studio generator is incremental in `build-cmake`; to use sccache locally,
  run from an x64 Native Tools Command Prompt with `sccache` in `PATH` and set
  `CMAKE_GENERATOR=Ninja`.

GitHub repository secrets: `SSH_PRIVATE_KEY`, `SSH_KNOWN_HOSTS`.
GitHub repository variables: `RUNNER_HOST_LINUX`, `RUNNER_HOST_MACOS`,
`RUNNER_HOST_WINDOWS`, `RUNNER_HOST_ANDROID`, `RUNNER_HOST_IOS`, optional `RUNNER_USER`.

## Examples

```bash
# One-shot: sync, start in screen, poll, fetch artifacts
ci/scripts/trigger.sh wb-linux linux --ref main --timeout 14400

# Step by step
info="$(ci/scripts/remote-build.sh wb-linux linux --ref main)"
echo "$info"                      # platform=linux run_id=... screen_session=... workdir=...
ci/scripts/poll-build.sh wb-linux /srv/webkit-browser linux-20260101T120000Z-1234
ci/scripts/fetch-artifacts.sh wb-linux /srv/webkit-browser linux

# Windows: first WebKit WinCairo build (hours, inside screen), then the browser
ci/scripts/trigger.sh wb-windows windows --timeout 28800

# Android and iOS
ci/scripts/trigger.sh wb-android android
ci/scripts/trigger.sh wb-macos ios

# From GitHub: Actions → "Build (SSH runners + screen)" → Run workflow (inputs: ref, platform, timeout_seconds)
```

The scripts print their output as `key=value` lines, so a CI step can read `run_id` and
`workdir` from `remote-build.sh` and pass them to `poll-build.sh`/`fetch-artifacts.sh`
(see `.github/workflows/build.yml`).

## Monitoring and recovery

```bash
# Which builds are running on a host?
ci/scripts/list-screens.sh wb-linux
# Attach interactively (detach with Ctrl-A then D) or tail the log instead
ci/scripts/attach.sh wb-linux webkit-build-linux-linux-20260101T120000Z-1234
ci/scripts/attach.sh wb-linux --log /srv/webkit-browser/logs/linux-20260101T120000Z-1234.log

# Kill a stuck session (the EXIT trap writes the markers with a non-zero exit code)
ssh builder@wb-linux 'screen -S webkit-build-linux-<run-id> -X quit'
```

Notes:

* `poll-build.sh` returns `13` when the screen session disappeared without leaving a
  `.done` marker (for example the host rebooted) and `124` on timeout. On timeout the
  session keeps running on the host; attach or kill it manually.
* Markers from failed or old runs stay under `<workdir>/logs/` for diagnosis. Remove
  `*.done`/`*.exit` older than a few days if you want a clean log directory;
  `screen-run.sh` also deletes stale markers for its own run id before starting.
* `remote-build.sh` replaces `<workdir>/src` with a fresh export of the requested ref
  (`git archive`), so generated files and previous edits never leak between runs.
  Build trees under `<workdir>/build` are incremental.
* The GitHub Actions jobs in `.github/workflows/build.yml` run on GitHub-hosted runners and
  build each platform directly; they do not use SSH or the scripts in this folder. The SSH
  scripts are optional for your own build hosts.
