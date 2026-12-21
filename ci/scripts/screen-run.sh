#!/usr/bin/env bash
# Runs INSIDE a remote `screen` session (or any shell). Executes the build command,
# writes its output to <workdir>/logs/<run-id>.log and, whatever happens, leaves
# completion markers so the polling side can detect the result:
#   <workdir>/logs/<run-id>.done   -> "EXIT=<code>\nFINISHED=<iso timestamp>\n"
#   <workdir>/logs/<run-id>.exit   -> "<code>\n"
#
# Usage: screen-run.sh <run-id> <workdir> <command...>
# Environment: RUN_PLATFORM (optional, for the log header)

set -uo pipefail

if [[ $# -lt 3 ]]; then
    echo "usage: $0 <run-id> <workdir> <command...>" >&2
    exit 2
fi

run_id="$1"; shift
workdir="$1"; shift
command=("$@")

log_dir="${workdir}/logs"
mkdir -p "${log_dir}"
log_file="${log_dir}/${run_id}.log"
done_file="${log_dir}/${run_id}.done"
exit_file="${log_dir}/${run_id}.exit"

# Never leave a stale marker from a previous run with the same id.
rm -f "${done_file}" "${exit_file}"

finish() {
    local code="$1"
    local stamp
    stamp="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    printf '%s\n' "${code}" > "${exit_file}.tmp"
    printf 'EXIT=%s\nFINISHED=%s\n' "${code}" "${stamp}" > "${done_file}.tmp"
    mv -f "${exit_file}.tmp" "${exit_file}"
    mv -f "${done_file}.tmp" "${done_file}"
}

on_exit() {
    local code=$?
    trap - EXIT INT TERM HUP
    {
        printf '\n[ci] command finished with exit code %s at %s\n' "${code}" "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    } >> "${log_file}" 2>/dev/null || true
    finish "${code}"
    exit "${code}"
}
trap on_exit EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

{
    printf '[ci] run id:   %s\n' "${run_id}"
    printf '[ci] platform: %s\n' "${RUN_PLATFORM:-unknown}"
    printf '[ci] workdir:  %s\n' "${workdir}"
    printf '[ci] host:     %s\n' "$(hostname 2>/dev/null || echo unknown)"
    printf '[ci] screen:   %s\n' "${STY:-not inside screen}"
    printf '[ci] started:  %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    printf '[ci] command:  %s\n\n' "${command[*]}"
} >> "${log_file}"

"${command[@]}" >> "${log_file}" 2>&1
