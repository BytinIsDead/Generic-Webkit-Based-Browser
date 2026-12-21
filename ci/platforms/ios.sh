#!/usr/bin/env bash
# Remote build script for iOS (run inside screen via ci/scripts/screen-run.sh).
# Archives the SwiftUI WKWebView app under ios/ with xcodebuild.
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE (Debug|Release), BUILD_ARGS, BUILD_CMD.
# Requirements on the build host: macOS with Xcode (not only Command Line Tools),
# an iOS SDK, and (for device archives) a signing identity + provisioning profile.
# Without signing credentials the script builds for the simulator (unsigned) instead.

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/ios}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
SCHEME="${IOS_SCHEME:-WebKitBrowser}"
BUILD_DIR="${WORKDIR}/build/ios-${BUILD_TYPE}"

echo "[ios] src=${SRC} scheme=${SCHEME} config=${BUILD_TYPE}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[ios] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

[[ -d "${SRC}/ios" ]] || { echo "ios/ project directory not found in ${SRC}" >&2; exit 20; }
command -v xcodebuild >/dev/null || { echo "xcodebuild is required (macOS with Xcode)" >&2; exit 21; }

PROJECT="$(find "${SRC}/ios" -maxdepth 2 -name '*.xcodeproj' | head -n1 || true)"
[[ -n "${PROJECT}" ]] || { echo "no .xcodeproj found under ios/" >&2; exit 22; }
echo "[ios] project: ${PROJECT}"

mkdir -p "${ARTIFACTS}" "${BUILD_DIR}"

if [[ -n "${IOS_TEAM_ID:-}" && -n "${IOS_PROVISIONING_PROFILE:-}" ]]; then
    echo "[ios] archiving for device distribution (team ${IOS_TEAM_ID})"
    ARCHIVE="${BUILD_DIR}/${SCHEME}.xcarchive"
    xcodebuild -project "${PROJECT}" -scheme "${SCHEME}" -configuration "${BUILD_TYPE}" \
        -archivePath "${ARCHIVE}" -destination 'generic/platform=iOS' \
        -allowProvisioningUpdates \
        DEVELOPMENT_TEAM="${IOS_TEAM_ID}" CODE_SIGN_STYLE=Manual \
        PROVISIONING_PROFILE_SPECIFIER="${IOS_PROVISIONING_PROFILE}" \
        archive ${BUILD_ARGS:-}
    echo "[ios] exporting IPA"
    EXPORT_DIR="${BUILD_DIR}/export"
    cat > "${BUILD_DIR}/ExportOptions.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
    <key>method</key><string>${IOS_EXPORT_METHOD:-development}</string>
    <key>teamID</key><string>${IOS_TEAM_ID}</string>
    <key>signingStyle</key><string>manual</string>
    <key>provisioningProfiles</key><dict>
        <key>com.webkitbrowser.ios</key><string>${IOS_PROVISIONING_PROFILE}</string>
    </dict>
</dict></plist>
PLIST
    xcodebuild -exportArchive -archivePath "${ARCHIVE}" -exportPath "${EXPORT_DIR}" \
        -exportOptionsPlist "${BUILD_DIR}/ExportOptions.plist"
    cp -f "${EXPORT_DIR}"/*.ipa "${ARTIFACTS}/" 2>/dev/null || true
    ( cd "${ARTIFACTS}" && shasum -a 256 *.ipa > SHA256SUMS.txt 2>/dev/null || true )
else
    echo "[ios] no signing credentials (IOS_TEAM_ID / IOS_PROVISIONING_PROFILE); building for the simulator instead"
    xcodebuild -project "${PROJECT}" -scheme "${SCHEME}" -configuration "${BUILD_TYPE}" \
        -sdk iphonesimulator -destination 'generic/platform=iOS Simulator' \
        -derivedDataPath "${BUILD_DIR}/DerivedData" CODE_SIGNING_ALLOWED=NO \
        build ${BUILD_ARGS:-}
    APP="$(find "${BUILD_DIR}/DerivedData/Build/Products" -maxdepth 2 -type d -name '*.app' | head -n1 || true)"
    [[ -n "${APP}" ]] || { echo "[ios] built .app not found under ${BUILD_DIR}/DerivedData/Build/Products" >&2; exit 23; }
    echo "[ios] simulator app: ${APP}"
    ARCHIVE="${ARTIFACTS}/webkit-browser-ios-simulator-${RUN_ID:-local}.zip"
    ditto -c -k --sequesterRsrc --keepParent "${APP}" "${ARCHIVE}"
    ( cd "${ARTIFACTS}" && shasum -a 256 "$(basename "${ARCHIVE}")" > "$(basename "${ARCHIVE}").sha256" )
fi

echo "[ios] artifacts:"
ls -la "${ARTIFACTS}"
echo "[ios] done"
