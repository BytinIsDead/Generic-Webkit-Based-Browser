#!/usr/bin/env bash
# Lists the WebKit Browser build screen sessions on a remote host.
# Usage: list-screens.sh <host>

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"

[[ $# -ge 1 ]] || die "usage: $0 <host> [--port <n>] [--user <u>] [--key <file>]"
host="$1"; shift
while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) REMOTE_SSH_PORT="${2:?}"; shift 2 ;;
        --user) REMOTE_USER="${2:?}"; shift 2 ;;
        --key)  REMOTE_SSH_KEY="${2:?}"; shift 2 ;;
        *) die "unknown option: $1" ;;
    esac
done

echo "Screen sessions on ${host} matching '${SCREEN_PREFIX}':"
remote_ssh "${host}" "screen -ls 2>/dev/null | grep '${SCREEN_PREFIX}' || echo '(none)'"
