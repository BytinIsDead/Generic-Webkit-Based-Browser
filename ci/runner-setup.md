# Optional: SSH + `screen` build runner setup

GitHub Actions no longer needs SSH build hosts: `.github/workflows/build.yml` builds the
active platforms (Linux, Windows and Android) directly on GitHub-hosted runners. The macOS
and iOS jobs are temporarily disabled. This guide is only for people who want to run
the same builds on their own machines with the `ci/scripts/` helpers.

`screen` is **mandatory for every build step longer than 30 minutes** (for example the
WebKit WinCairo build on Windows, which takes hours). A closed SSH connection, a network
drop or a CI job restart must not kill a running build.

```
GitHub Actions job ──ssh──▶ build host
                              └─ screen -dmS webkit-build-<platform>-<run-id>
                                   └─ ci/scripts/screen-run.sh <run-id> <workdir> ci/platforms/<platform>.sh
                                        ├─ logs/<run-id>.log   (build output)
                                        └─ logs/<run-id>.done  (EXIT=<code>, FINISHED=<iso>)  ← polled by CI
```

## 1. Build host preparation

Use a dedicated, unprivileged user called `builder`. Do not use a personal account.

```bash
# Debian / Ubuntu build host
sudo useradd --create-home --shell /bin/bash builder
sudo apt-get update
sudo apt-get install -y openssh-server screen rsync tar git curl ca-certificates
# Browser build dependencies (Unix WPE + X11/cairo compile host, Debian sid):
sudo apt-get install -y build-essential cmake ninja-build pkg-config \
    libwpewebkit-2.0-dev libx11-dev libcairo2-dev libegl-dev libgl-dev libgles-dev libsoup-3.0-dev
```

```bash
# Fedora / RHEL family
sudo dnf install -y openssh-server screen rsync tar git
sudo dnf install -y gcc-c++ cmake ninja-build pkgconf-pkg-config \
    wpewebkit-devel libX11-devel cairo-devel mesa-libEGL-devel mesa-libGLES-devel libsoup3-devel
```

```bash
# macOS build host (make sure Remote Login is enabled: System Settings → General → Sharing)
brew install screen cmake ninja
xcode-select --install          # Xcode Command Line Tools (clang, SDKs)
brew install cmake ninja python   # macOS uses the system WebKit (WKWebView) and AppKit; no Qt, no GTK
# For iOS builds install the full Xcode from the App Store and select it:
sudo xcode-select -s /Applications/Xcode.app/Contents/Developer
```

Windows build host: the SSH server must provide a POSIX shell for the orchestration
scripts (`screen`, `bash`, `git`, `tar`). Install **MSYS2** or **Git for Windows** and add
`/usr/bin` (MSYS2) with the `screen`, `git`, `tar`, `zip` packages to the SSH user's
environment, or run the OpenSSH Server on Windows and point its default shell at
`C:\msys64\usr\bin\bash.exe -l`. WSL2 with `openssh-server` + `screen` inside the
distribution works as well. Install **Visual Studio Build Tools 2022** with the
"Desktop development with C++" workload, Python 3, Ruby and Perl for WebKit's
`Tools/Scripts/build-webkit`. WinCairo prerequisite libraries are installed by WebKit's own
`Tools/Scripts/update-webkit-wincairo-libs` (run with `WEBKIT_LIBRARIES` set).

Android build host: JDK 17, Android SDK command-line tools, platform tools and the
platform/build-tools versions required by `android/app/build.gradle.kts`, plus the NDK if
the WPEView integration needs it. Accept the SDK licenses (`sdkmanager --licenses`) and set
`ANDROID_HOME` for the `builder` user.

## 2. SSH keys

Generate a dedicated key pair for CI on a trusted machine (never commit it):

```bash
ssh-keygen -t ed25519 -N '' -C 'webkit-browser-ci' -f ~/.ssh/webkit_browser_ci
```

Install the **public** key on every build host for the `builder` user:

```bash
ssh builder@build-host 'install -d -m 700 ~/.ssh && cat >> ~/.ssh/authorized_keys' < ~/.ssh/webkit_browser_ci.pub
```

Recommended restrictions for the `authorized_keys` entry (keep them on one line):

```
restrict,command="/usr/bin/env bash -lc 'exec $SSH_ORIGINAL_COMMAND'" ssh-ed25519 AAAA... webkit-browser-ci
```

`restrict` disables port forwarding, agent forwarding and pty allocation. The forced
command keeps the `ssh host '<command>'` calls from the CI scripts working; drop the
`command=` part if you do not need the restriction.

Store the **private** key and the host keys as GitHub repository secrets:

* `SSH_PRIVATE_KEY` — contents of `~/.ssh/webkit_browser_ci`
* `SSH_KNOWN_HOSTS` — output of `ssh-keyscan -p 22 build-host` (pin the host keys)

Store the host names (and optional user) as repository **variables**:

| Variable | Meaning |
| --- | --- |
| `RUNNER_HOST_LINUX` | SSH host name or IP of the Linux build host |
| `RUNNER_HOST_MACOS` | SSH host name or IP of the macOS build host |
| `RUNNER_HOST_WINDOWS` | SSH host name or IP of the Windows build host (or Linux host driving `windows.sh`) |
| `RUNNER_HOST_ANDROID` | SSH host name or IP of the Android build host |
| `RUNNER_HOST_IOS` | SSH host name or IP of the macOS host used for iOS archives |
| `RUNNER_USER` | SSH user name (default `builder`) |

The private key is written to `~/.ssh/id_ci` on the GitHub-hosted job runner with mode 600.
If `SSH_KNOWN_HOSTS` is empty the scripts use `StrictHostKeyChecking=accept-new` on the
first connection.

Local `~/.ssh/config` alias (optional, for manual runs):

```
Host wb-linux
    HostName build-linux.example.com
    User builder
    IdentityFile ~/.ssh/webkit_browser_ci
    IdentitiesOnly yes
    ServerAliveInterval 30
    ServerAliveCountMax 6
```

Firewall: allow TCP/22 (or your custom `REMOTE_SSH_PORT`) from the internet or from your
CI network to the build hosts only. The workflows run their orchestration jobs on
GitHub-hosted `ubuntu-latest` runners, so allow GitHub's published runner IP ranges (or
reach the hosts through a VPN / jump host). No self-hosted GitHub runner is needed.

## 3. Runner directory layout

Every build host uses one work directory (default `/srv/webkit-browser`, override with
`REMOTE_WORKDIR` or `--workdir`):

```
/srv/webkit-browser/
├── src/                       # source tree synced by remote-build.sh (replaced on each run)
├── build/                     # CMake / Xcode / Gradle build trees per platform
├── logs/<run-id>.log          # build output (tee'd by screen-run.sh)
├── logs/<run-id>.done         # completion marker: EXIT=<code> + FINISHED=<iso time>
├── logs/<run-id>.exit         # plain exit code
├── artifacts/<platform>/      # finished packages (tar.gz, zip, apk, ipa, dmg, ...)
└── webkit/                    # (windows target) WebKit WinCairo source + build tree
```

Create it once:

```bash
ssh builder@build-host 'sudo mkdir -p /srv/webkit-browser/{src,build,logs,artifacts} && sudo chown -R builder:builder /srv/webkit-browser'
```

`remote-build.sh` also creates the per-run directories (`src`, `logs`, `artifacts/<platform>`)
before it starts the build.

## 4. Verify the runner

```bash
# 1. screen is available and SSH works without a password
ssh builder@build-host 'command -v screen && screen --version'

# 2. Start a tiny detached session and check it survives the SSH connection closing
ssh builder@build-host 'screen -dmS webkit-build-test bash -c "sleep 30; date > /tmp/screen-ok"'
ssh builder@build-host 'screen -ls'

# 3. Toolchains
ssh builder@build-host 'cmake --version; clang++ --version | head -1; pkg-config --modversion wpe-webkit-2.0 2>/dev/null || true'
```

## 5. Cleanup and maintenance

* Remove old logs and artifacts on the host to keep disk usage bounded:
  `find /srv/webkit-browser/logs -name '*.log' -mtime +30 -delete` and the same for
  `artifacts/`. The stale `.done`/`.exit` markers are removed by `screen-run.sh` at the start
  of a run with the same run id.
* `screen -wipe` removes dead `screen` entries from `screen -ls`.
* Kill a stuck build: `ssh build-host 'screen -S <session> -X quit'` (see `ci/scripts/list-screens.sh`).
* The first WebKit WinCairo build needs a lot of disk (tens of GB) and time. Keep the WebKit
  checkout and `WebKitBuild/Release` under `/srv/webkit-browser/webkit` between runs so later
  builds are incremental (`SKIP_WEBKIT_BUILD=1` reuses the existing WinCairo build).
