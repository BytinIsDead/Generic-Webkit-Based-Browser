#!/usr/bin/env bash
# Remote build script for Android (run inside screen via ci/scripts/screen-run.sh).
# Builds the WPE WebKit based Android app under android/ with Gradle.
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE (Release by default; CI never builds Debug), BUILD_ARGS, BUILD_CMD.
# Requirements on the build host: JDK 17, Android SDK (ANDROID_HOME / ANDROID_SDK_ROOT),
# accepted licenses, and the WPEView artifact resolving from the configured repositories.

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/android}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"

echo "[android] src=${SRC} buildType=${BUILD_TYPE} jobs=${JOBS}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[android] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

[[ -d "${SRC}/android" ]] || { echo "android/ project directory not found in ${SRC}" >&2; exit 20; }
command -v java >/dev/null || { echo "JDK 17 is required (java not found)" >&2; exit 21; }
export ANDROID_HOME="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-${HOME}/Android/Sdk}}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"
[[ -d "${ANDROID_HOME}" ]] || { echo "Android SDK not found. Set ANDROID_HOME (looked in ${ANDROID_HOME})" >&2; exit 22; }

cd "${SRC}/android"
if [[ -x ./gradlew ]]; then
    GRADLE=(./gradlew --no-daemon)
else
    command -v gradle >/dev/null || { echo "No ./gradlew wrapper and no gradle on PATH" >&2; exit 23; }
    GRADLE=(gradle --no-daemon)
fi

TASK="assemble${BUILD_TYPE}"
echo "[android] running ${GRADLE[*]} ${TASK} ${BUILD_ARGS:-}"
"${GRADLE[@]}" "${TASK}" --console=plain -Dorg.gradle.jvmargs="-Xmx2g" ${BUILD_ARGS:-}

mkdir -p "${ARTIFACTS}"
shopt -s nullglob
found=0
for apk in app/build/outputs/apk/*/*.apk app/build/outputs/apk/*.apk; do
    [[ -f "${apk}" ]] || continue
    cp -f "${apk}" "${ARTIFACTS}/$(basename "${apk}")"
    found=1
done
shopt -u nullglob
if [[ "${found}" == "0" ]]; then
    echo "[android] no APK found under android/app/build/outputs/apk" >&2
    exit 24
fi
( cd "${ARTIFACTS}" && sha256sum *.apk > SHA256SUMS.txt )
echo "[android] artifacts:"
ls -la "${ARTIFACTS}"
echo "[android] done"
