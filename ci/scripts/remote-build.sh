#!/usr/bin/env bash
# Starts a long build on a remote SSH host inside a detached GNU screen session.
#
# Flow enforced here:
#   this script --ssh--> remote host --> screen -dmS webkit-build-<platform>-<run-id>
#                                        --> screen-run.sh <run-id> <workdir> <build command>
#
# The script returns as soon as the screen session has been started. The caller
# then uses poll-build.sh to wait for the completion marker.
#
# Usage:
#   remote-build.sh <host> <platform> [--ref <git-ref>] [--timeout <sec>] [--workdir <dir>]
#                   [--no-sync]
# Environment:
#   REMOTE_USER, REMOTE_WORKDIR, REMOTE_SSH_PORT, REMOTE_SSH_KEY, GIT_REF, BUILD_TIMEOUT
#   REMOTE_REPO_URL  (default: origin URL of this clone, synced with git archive over ssh)
# Output (stdout, one key=value per line): platform, run_id, screen_session, remote_log, workdir

set -euo pipefail
# shellcheck source=ci/scripts/lib.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"

[[ $# -ge 2 ]] || die "usage: $0 <host> <platform> [--ref <ref>] [--timeout <sec>] [--workdir <dir>] [--no-sync]"
host="$1"; platform="$2"; shift 2

SYNC=1
parse_common_args "$@"
for arg in "${REMAINING_ARGS[@]:-}"; do
    case "${arg}" in
        --no-sync) SYNC=0 ;;
        "") ;;
        *) die "unexpected argument: ${arg}" ;;
    esac
done

need_cmd ssh
[[ -n "${host}" ]] || die "host must not be empty"
case "${platform}" in
    linux|macos|windows|android|ios) ;;
    *) die "unknown platform '${platform}' (expected linux, macos, windows, android or ios)" ;;
esac

REF="${ARG_REF:-$(git -C "${CI_REPO_ROOT}" rev-parse --abbrev-ref HEAD 2>/dev/null || echo main)}"
RUN_ID="$(run_id_for "${platform}")"
SESSION="$(screen_session_for "${platform}" "${RUN_ID}")"
WORKDIR="${ARG_WORKDIR}"
LOGS="${WORKDIR}/logs"

ssh_q() { printf '%q' "$1"; }

# ---------------------------------------------------------------------------
# 1. Check the remote host: screen, bash, rsync/tar and the layout.
# ---------------------------------------------------------------------------
log "checking remote host ${host} (user ${REMOTE_USER})"
remote_ssh "${host}" "command -v screen >/dev/null 2>&1 || { echo 'screen is not installed on the build host' >&2; exit 10; }; command -v bash >/dev/null 2>&1 || exit 11; mkdir -p $(ssh_q "${WORKDIR}/src") $(ssh_q "${WORKDIR}/logs") $(ssh_q "${WORKDIR}/artifacts/${platform}")"

# ---------------------------------------------------------------------------
# 2. Sync the source tree (except .git and local build output) to the host.
#    Uses git archive of the chosen ref when available, otherwise rsync/tar over ssh.
# ---------------------------------------------------------------------------
if [[ "${SYNC}" == "1" ]]; then
    log "syncing source (ref ${REF}) to ${host}:${WORKDIR}/src"
    stage="$(mktemp -d)"
    trap 'rm -rf "${stage}"' EXIT
    if git -C "${CI_REPO_ROOT}" rev-parse --verify --quiet "${REF}^{commit}" >/dev/null 2>&1; then
        git -C "${CI_REPO_ROOT}" archive --format=tar "${REF}" | tar -xf - -C "${stage}"
    else
        # Not a git checkout (or ref missing): copy the working tree without build output.
        tar -C "${CI_REPO_ROOT}" --exclude='./.git' --exclude='./build' --exclude='./artifacts' \
            --exclude='./.cache' --exclude='*/build' --exclude='./ios/build' --exclude='./android/.gradle' \
            -cf - . | tar -xf - -C "${stage}"
    fi
    # Pack, send, unpack on the remote host (no rsync daemon needed; works on Windows-hosted WSL/SSH too).
    tar -C "${stage}" -czf - . | remote_ssh "${host}" "rm -rf $(ssh_q "${WORKDIR}/src") && mkdir -p $(ssh_q "${WORKDIR}/src") && tar -xzf - -C $(ssh_q "${WORKDIR}/src")"
    rm -rf "${stage}"
    trap - EXIT
fi

# ---------------------------------------------------------------------------
# 3. Start the detached screen session.
#    The inner shell is started with `sh -c` inside screen; screen runs it with
#    the user's shell so nohup/tty issues do not apply. The command itself is the
#    platform script from ci/platforms/ (or $BUILD_CMD override).
# ---------------------------------------------------------------------------
# Find the platform script that was shipped with the source.
case "${platform}" in
    windows) PLATFORM_SCRIPT="ci/platforms/windows.ps1" ;;
    *)       PLATFORM_SCRIPT="ci/platforms/${platform}.sh" ;;
esac

if [[ -n "${BUILD_CMD:-}" ]]; then
    inner_cmd="$(printf 'SRC=%q WORKDIR=%q ARTIFACTS=%q RUN_ID=%q CI_REF=%q BUILD_TIMEOUT=%q bash %q %q %q bash -c %q' \
        "${WORKDIR}/src" "${WORKDIR}" "${WORKDIR}/artifacts/${platform}" "${RUN_ID}" "${REF}" "${ARG_TIMEOUT}" \
        "${WORKDIR}/src/ci/scripts/screen-run.sh" "${RUN_ID}" "${WORKDIR}" "${BUILD_CMD}")"
else
    inner_cmd="$(printf 'SRC=%q WORKDIR=%q ARTIFACTS=%q RUN_ID=%q CI_REF=%q BUILD_TIMEOUT=%q bash %q %q %q bash %q' \
        "${WORKDIR}/src" "${WORKDIR}" "${WORKDIR}/artifacts/${platform}" "${RUN_ID}" "${REF}" "${ARG_TIMEOUT}" \
        "${WORKDIR}/src/ci/scripts/screen-run.sh" "${RUN_ID}" "${WORKDIR}" "${WORKDIR}/src/${PLATFORM_SCRIPT}")"
fi

log "starting screen session ${SESSION} on ${host}"
remote_ssh "${host}" "screen -dmS $(ssh_q "${SESSION}") bash -c $(ssh_q "${inner_cmd}"); sleep 0.2; screen -ls | grep -q $(ssh_q "${SESSION}") || { echo 'screen session did not stay alive' >&2; exit 12; }"

log "build started: run_id=${RUN_ID} session=${SESSION} log=${LOGS}/${RUN_ID}.log"
printf 'platform=%s\nrun_id=%s\nscreen_session=%s\nremote_log=%s\nworkdir=%s\nref=%s\n' \
    "${platform}" "${RUN_ID}" "${SESSION}" "${LOGS}/${RUN_ID}.log" "${WORKDIR}" "${REF}"
