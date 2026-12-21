#!/usr/bin/env bash
# One-shot local trigger: start a remote build, poll it, and fetch its artifacts.
#
# Usage:
#   trigger.sh <host> <platform> [--ref <git-ref>] [--timeout <sec>] [--no-fetch] [--no-sync]
# Environment: REMOTE_USER, REMOTE_SSH_PORT, REMOTE_SSH_KEY, BUILD_CMD, POLL_INTERVAL

set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${here}/lib.sh"

[[ $# -ge 2 ]] || die "usage: $0 <host> <platform> [--ref <ref>] [--timeout <sec>] [--no-fetch] [--no-sync]"
host="$1"; platform="$2"; shift 2

NO_FETCH=0
start_args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --no-fetch) NO_FETCH=1; shift ;;
        --ref|--timeout|--workdir|--port|--user|--key)
            start_args+=("$1" "${2:?}"); shift 2 ;;
        --no-sync) start_args+=("$1"); shift ;;
        *) die "unknown option: $1" ;;
    esac
done

info="$("${here}/remote-build.sh" "${host}" "${platform}" "${start_args[@]}")"
printf '%s\n' "${info}"
workdir="$(printf '%s\n' "${info}" | sed -n 's/^workdir=//p')"
run_id="$(printf '%s\n' "${info}" | sed -n 's/^run_id=//p')"
[[ -n "${run_id}" ]] || die "could not parse run id from remote-build output"

set +e
"${here}/poll-build.sh" "${host}" "${workdir}" "${run_id}" \
    --local-log "${CI_REPO_ROOT}/artifacts/${platform}/${run_id}.log"
code=$?
set -e

if [[ "${code}" == "0" && "${NO_FETCH}" == "0" ]]; then
    "${here}/fetch-artifacts.sh" "${host}" "${workdir}" "${platform}" --run-id "${run_id}"
fi
exit "${code}"
