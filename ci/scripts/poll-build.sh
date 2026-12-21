#!/usr/bin/env bash
# Polls a remote build started by remote-build.sh until the completion marker exists.
# Streams new log lines to stdout (and optionally to a local file) while polling.
#
# Usage:
#   poll-build.sh <host> <workdir> <run-id> [--interval <sec>] [--timeout <sec>] [--local-log <file>]
# Exit status: the remote command's exit code, or 124 on timeout, or 13 if the remote
# host reports that neither the session nor the markers exist any more.

set -euo pipefail
# shellcheck source=ci/scripts/lib.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"

[[ $# -ge 3 ]] || die "usage: $0 <host> <workdir> <run-id> [--interval <sec>] [--timeout <sec>] [--local-log <file>]"
host="$1"; workdir="$2"; run_id="$3"; shift 3

INTERVAL="${POLL_INTERVAL:-15}"
TIMEOUT="${ARG_TIMEOUT:-${BUILD_TIMEOUT:-21600}}"
LOCAL_LOG=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --interval) INTERVAL="${2:?}"; shift 2 ;;
        --timeout)  TIMEOUT="${2:?}"; shift 2 ;;
        --local-log) LOCAL_LOG="${2:?}"; shift 2 ;;
        --port) REMOTE_SSH_PORT="${2:?}"; shift 2 ;;
        --user) REMOTE_USER="${2:?}"; shift 2 ;;
        --key)  REMOTE_SSH_KEY="${2:?}"; shift 2 ;;
        *) die "unknown option: $1" ;;
    esac
done

need_cmd ssh
LOG="${workdir}/logs/${run_id}.log"
DONE="${workdir}/logs/${run_id}.done"
EXITF="${workdir}/logs/${run_id}.exit"

offset_file="$(mktemp)"
trap 'rm -f "${offset_file}"' EXIT
offset=0

if [[ -n "${LOCAL_LOG}" ]]; then
    mkdir -p "$(dirname "${LOCAL_LOG}")"
    : > "${LOCAL_LOG}"
fi

echo_log() {
    if [[ -n "${LOCAL_LOG}" ]]; then
        printf '%s\n' "$1" | tee -a "${LOCAL_LOG}"
    else
        printf '%s\n' "$1"
    fi
}

# Fetch log bytes from the given byte offset, print them and update the offset.
fetch_log() {
    local chunk
    # dd prints the log from the previous offset; byte counts keep the stream exact.
    chunk="$(remote_ssh "${host}" "if [ -f $(printf '%q' "${LOG}") ]; then tail -c +$((offset + 1)) $(printf '%q' "${LOG}"); fi" 2>/dev/null || true)"
    if [[ -n "${chunk}" ]]; then
        offset=$(( offset + $(printf '%s' "${chunk}" | wc -c) ))
        echo_log "${chunk}"
    fi
}

log "polling ${host}:${DONE} every ${INTERVAL}s (timeout ${TIMEOUT}s)"
deadline=$(( $(date +%s) + TIMEOUT ))
while :; do
    fetch_log
    safe_id="${run_id//[^A-Za-z0-9_-]/_}"
    status="$(remote_ssh "${host}" "if [ -f $(printf '%q' "${DONE}") ]; then echo DONE; grep -E '^EXIT=' $(printf '%q' "${DONE}") || echo EXIT=1; elif screen -ls 2>/dev/null | grep -q $(printf '%q' "${safe_id}"); then echo RUNNING; else echo MISSING; fi" 2>/dev/null || echo UNREACHABLE)"
    if [[ "${status}" == DONE* ]]; then
        fetch_log
        code="$(printf '%s\n' "${status}" | sed -n 's/^EXIT=//p' | head -n1)"
        [[ "${code}" =~ ^[0-9]+$ ]] || code=1
        log "build ${run_id} finished with exit code ${code}"
        exit "${code}"
    fi
    if [[ "${status}" == "MISSING" ]]; then
        # The marker is absent and no screen session is alive. Wait once more in case the
        # marker was written between the two checks, then fail clearly.
        sleep 1
        if remote_ssh "${host}" "test -f $(printf '%q' "${DONE}")" 2>/dev/null; then
            continue
        fi
        log "screen session for ${run_id} is gone and no completion marker exists"
        exit 13
    fi
    if [[ "${status}" == "UNREACHABLE" ]]; then
        log "warning: host ${host} unreachable, retrying"
    fi
    if (( $(date +%s) >= deadline )); then
        fetch_log
        log "timeout after ${TIMEOUT}s waiting for ${run_id}"
        if [[ -n "${LOCAL_LOG}" ]]; then
            echo_log "[ci] TIMEOUT waiting for ${run_id} (session still running remotely; attach or kill it manually)"
        fi
        exit 124
    fi
    sleep "${INTERVAL}"
done
