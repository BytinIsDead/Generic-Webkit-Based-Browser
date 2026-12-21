#!/usr/bin/env bash
# Copies the build artifacts of a finished run from the build host to the local machine.
#
# Usage:
#   fetch-artifacts.sh <host> <workdir> <platform> [--out <dir>] [--run-id <id>]
# Default output directory: ./artifacts/<platform>
# The remote side is <workdir>/artifacts/<platform>/.
# Uses rsync when available on both ends, otherwise tar over ssh.

set -euo pipefail
# shellcheck source=ci/scripts/lib.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"

[[ $# -ge 3 ]] || die "usage: $0 <host> <workdir> <platform> [--out <dir>] [--run-id <id>]"
host="$1"; workdir="$2"; platform="$3"; shift 3

OUT="${CI_REPO_ROOT}/artifacts/${platform}"
RUN_ID=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --out)    OUT="${2:?}"; shift 2 ;;
        --run-id) RUN_ID="${2:?}"; shift 2 ;;
        --port)   REMOTE_SSH_PORT="${2:?}"; shift 2 ;;
        --user)   REMOTE_USER="${2:?}"; shift 2 ;;
        --key)    REMOTE_SSH_KEY="${2:?}"; shift 2 ;;
        *) die "unknown option: $1" ;;
    esac
done

need_cmd ssh
REMOTE_DIR="${workdir}/artifacts/${platform}"
mkdir -p "${OUT}"

exists="$(remote_ssh "${host}" "if [ -d $(printf '%q' "${REMOTE_DIR}") ]; then find $(printf '%q' "${REMOTE_DIR}") -maxdepth 1 -type f | wc -l; else echo 0; fi")"
if [[ "${exists}" == "0" ]]; then
    log "no artifact files found in ${host}:${REMOTE_DIR}"
    exit 1
fi

if command -v rsync >/dev/null 2>&1; then
    log "rsyncing ${host}:${REMOTE_DIR}/ -> ${OUT}/"
    rsync -az --info=stats1 -e "ssh $(ssh_opts | tr '\n' ' ')" \
        "${host}:${REMOTE_DIR}/" "${OUT}/"
else
    log "rsync not available locally; using tar over ssh"
    remote_ssh "${host}" "tar -C $(printf '%q' "${REMOTE_DIR}") -czf - ." | tar -xzf - -C "${OUT}"
fi

if [[ -n "${RUN_ID}" ]]; then
    remote_ssh "${host}" "cp -f $(printf '%q' "${workdir}/logs/${RUN_ID}.log") $(printf '%q' "${OUT}/${RUN_ID}.log") 2>/dev/null || true" || true
fi

log "artifacts in ${OUT}:"
ls -la "${OUT}" >&2
