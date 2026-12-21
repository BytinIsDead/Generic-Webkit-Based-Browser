#!/usr/bin/env bash
# Attaches to (or tails) a running remote build session started by remote-build.sh.
#
# Usage:
#   attach.sh <host> <screen-session> [--tail]
#   attach.sh <host> --log <remote-log-path> [--lines <n>]
#
# --tail follows the session's log file instead of attaching to the screen session
# (useful in non-interactive terminals or CI logs). Ctrl-A D detaches from screen.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"

[[ $# -ge 2 ]] || die "usage: $0 <host> <screen-session> | <host> --log <path> [--lines N]"
host="$1"; shift

MODE="attach"
TARGET=""
LINES="200"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --tail)  MODE="tail"; shift ;;
        --log)   MODE="tail"; TARGET="${2:?}"; shift 2 ;;
        --lines) LINES="${2:?}"; shift 2 ;;
        --port)  REMOTE_SSH_PORT="${2:?}"; shift 2 ;;
        --user)  REMOTE_USER="${2:?}"; shift 2 ;;
        --key)   REMOTE_SSH_KEY="${2:?}"; shift 2 ;;
        *)       TARGET="$1"; shift ;;
    esac
done
[[ -n "${TARGET}" ]] || die "missing screen session name or --log path"

if [[ "${MODE}" == "attach" ]]; then
    need_cmd ssh
    # -t allocates a tty so screen can attach interactively.
    exec ssh -t $(ssh_opts | tr '\n' ' ') "${REMOTE_USER}@${host}" "screen -r $(printf '%q' "${TARGET}")"
else
    remote_ssh "${host}" "tail -n $(printf '%q' "${LINES}") -f $(printf '%q' "${TARGET}")"
fi
