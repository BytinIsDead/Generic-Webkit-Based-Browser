#!/usr/bin/env bash
# Shared helpers for the WebKit Browser SSH + screen CI scripts.
# Source this file; do not execute it directly.

set -euo pipefail

CI_SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CI_REPO_ROOT="$(cd "${CI_SCRIPT_DIR}/../.." && pwd)"

# Remote layout. Override any value from the environment or with --workdir.
REMOTE_USER="${REMOTE_USER:-builder}"
REMOTE_WORKDIR="${REMOTE_WORKDIR:-/srv/webkit-browser}"
REMOTE_SSH_PORT="${REMOTE_SSH_PORT:-22}"
REMOTE_SSH_KEY="${REMOTE_SSH_KEY:-}"
SSH_CONNECT_TIMEOUT="${SSH_CONNECT_TIMEOUT:-20}"

# Screen session names are prefixed so several platforms can build on one host.
SCREEN_PREFIX="webkit-build"

log()  { printf '[ci] %s\n' "$*" >&2; }
die()  { printf '[ci] ERROR: %s\n' "$*" >&2; exit 1; }

need_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "missing required command: $1"
}

# ssh_opts: prints the common ssh options (one per argument).
ssh_opts() {
    local opts=(-o "BatchMode=yes" -o "StrictHostKeyChecking=accept-new"
                -o "ConnectTimeout=${SSH_CONNECT_TIMEOUT}"
                -o "ServerAliveInterval=30" -o "ServerAliveCountMax=6"
                -p "${REMOTE_SSH_PORT}")
    if [[ -n "${REMOTE_SSH_KEY}" ]]; then
        opts+=(-i "${REMOTE_SSH_KEY}" -o "IdentitiesOnly=yes")
    fi
    printf '%s\n' "${opts[@]}"
}

# remote_ssh <host> <remote-command...>
remote_ssh() {
    local host="$1"; shift
    local -a opts=()
    mapfile -t opts < <(ssh_opts)
    local target="${host}"
    if [[ "${host}" != *@* ]]; then
        target="${REMOTE_USER}@${host}"
    fi
    ssh "${opts[@]}" "${target}" "$@"
}

# run_id_for <platform>: a unique, sortable run identifier.
run_id_for() {
    local platform="$1"
    printf '%s-%s-%s' "${platform}" "$(date -u +%Y%m%dT%H%M%SZ)" "$$"
}

# screen_session_for <platform> <run-id>
screen_session_for() {
    local platform="$1" run_id="$2"
    # screen names cannot contain '.' or ':' and are limited in length.
    local safe="${run_id//[^A-Za-z0-9_-]/_}"
    printf '%s-%s-%s' "${SCREEN_PREFIX}" "${platform}" "${safe}"
}

# parse_common_args: handles --ref, --timeout, --workdir, --port, --user, --key and
# stores results in the caller's variables: ARG_REF, ARG_TIMEOUT, ARG_WORKDIR.
parse_common_args() {
    ARG_REF="${GIT_REF:-}"
    ARG_TIMEOUT="${BUILD_TIMEOUT:-21600}"   # 6 hours default: WebKit builds are long
    ARG_WORKDIR="${REMOTE_WORKDIR}"
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --ref)      ARG_REF="${2:?--ref needs a value}"; shift 2 ;;
            --timeout)  ARG_TIMEOUT="${2:?--timeout needs seconds}"; shift 2 ;;
            --workdir)  ARG_WORKDIR="${2:?--workdir needs a value}"; shift 2 ;;
            --port)     REMOTE_SSH_PORT="${2:?--port needs a value}"; shift 2 ;;
            --user)     REMOTE_USER="${2:?--user needs a value}"; shift 2 ;;
            --key)      REMOTE_SSH_KEY="${2:?--key needs a value}"; shift 2 ;;
            --)         shift; break ;;
            -*)         die "unknown option: $1" ;;
            *)          break ;;
        esac
    done
    REMAINING_ARGS=("$@")
}
