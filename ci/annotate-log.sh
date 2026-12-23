#!/usr/bin/env bash
# Prints GitHub Actions error annotations from a build log:
#   - one escaped annotation with the last 25 lines (emitted FIRST so GitHub's
#     limit of 10 error annotations per step never drops the real failure)
#   - up to 8 matching error lines (kept below the limit)
# Usage: ci/annotate-log.sh <logfile> [max-error-lines]
set -uo pipefail

log="${1:-}"
max="${2:-8}"
[ -n "${log}" ] && [ -f "${log}" ] || exit 0
[ "${max}" -gt 8 ] && max=8

# Workflow command escaping: % -> %25, drop CR. The tail joins lines with %0A.
esc() {
    local line="$1"
    line="${line//%/%25}"
    line="${line//$'\r'/}"
    printf '%s' "${line}"
}

# Tail annotation first. GitHub accepts at most 10 error annotations per step and
# silently drops the rest, so the most useful annotation must come first.
printf '::error title=Last lines of %s::' "$(basename "${log}")"
tail -n 25 "${log}" 2>/dev/null | while IFS= read -r line || [ -n "${line}" ]; do
    printf '%s%%0A' "$(esc "${line}")"
done
printf '\n'

# Real failure markers only. Avoid bare "error"/"failure"/"not found", which match
# generated file names such as Error.h or commit messages.
pattern='fatal error|error:|FAILED:|ninja: build stopped|CMake Error|LNK[0-9]{4}|MSB[0-9]{4}|undefined reference|unresolved external|What went wrong|no space left on device|out of memory'
noise='Performing Test|Check for Working|Check if the compiler|Looking for |CMake Warning|Node\.js 20|actions/|deprecat|^-- |TRACER|^warning: |warning [A-Z]+[0-9]+|^[[:space:]]*$|^Generating |^HEAD is now at '

count=0
while IFS= read -r line || [ -n "${line}" ]; do
    [ -n "${line}" ] || continue
    if printf '%s\n' "${line}" | grep -qiE "${pattern}" && ! printf '%s\n' "${line}" | grep -qiE "${noise}"; then
        printf '::error::%s\n' "$(esc "${line}")"
        count=$((count + 1))
        [ "${count}" -ge "${max}" ] && break
    fi
done < <(grep -aiE "${pattern}" "${log}" 2>/dev/null || true)
