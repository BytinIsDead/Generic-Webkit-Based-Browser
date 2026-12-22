#!/usr/bin/env bash
# Prints GitHub Actions error annotations from a build log:
#   - matching error lines (filtered to drop harmless CMake probe noise)
#   - an escaped tail of the log so the real failure is visible in the Checks UI
# Usage: ci/annotate-log.sh <logfile> [max-error-lines]
set -uo pipefail

log="${1:-}"
max="${2:-30}"
[ -n "${log}" ] && [ -f "${log}" ] || exit 0

pattern='error|fatal|failed|failure|exception|not found|What went wrong|undefined reference|unresolved external|ninja: build stopped|CMake Error'
noise='Performing Test|Check for Working|Check if the compiler|Looking for |CMake Warning|Node\.js 20|actions/|deprecat|^-- |TRACER|^warning: |warning [A-Z]+[0-9]+|^[[:space:]]*$'

emit() {
    local line="$1"
    line="${line//%/%25}"
    line="${line//$'\r'/}"
    printf '::error::%s\n' "${line}"
}

count=0
while IFS= read -r line || [ -n "${line}" ]; do
    [ -n "${line}" ] || continue
    if printf '%s\n' "${line}" | grep -qiE "${pattern}" && ! printf '%s\n' "${line}" | grep -qiE "${noise}"; then
        emit "${line}"
        count=$((count + 1))
        [ "${count}" -ge "${max}" ] && break
    fi
done < <(grep -aiE "${pattern}" "${log}" 2>/dev/null || true)

# Tail annotation: GitHub workflow commands accept %0A for newlines and %25 for a literal %.
printf '::error title=Last lines of %s::' "$(basename "${log}")"
tail -n 25 "${log}" 2>/dev/null | while IFS= read -r line || [ -n "${line}" ]; do
    line="${line//%/%25}"
    line="${line//$'\r'/}"
    printf '%s%%0A' "${line}"
done
printf '\n'
