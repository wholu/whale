#!/usr/bin/env bash
# Submit whale.app to Apple's notary service, staple the ticket, and emit the
# zip that should actually be distributed (stapling adds metadata that a plain
# zip rebuild would drop, so the final archive is created with `ditto`).
#
# Usage: scripts/notarize-macos.sh <path/to/whale.app> [output.zip]
# Environment:
#   WHALE_NOTARY_PROFILE  keychain profile created with
#                       `xcrun notarytool store-credentials whale-notary \
#                          --apple-id ... --team-id ... --password <app-specific>`
#                       (default: whale-notary)
#
# Prerequisites (see docs/guides/linux-macos-packaging.md):
#   * the app was signed with a Developer ID Application identity, hardened
#     runtime on, and every nested binary signed first (package-macos.sh does
#     this when WHALE_CODESIGN_IDENTITY is set);
#   * the signing machine has network access to Apple's notary service.
set -euo pipefail

if [ "$(uname -s)" != "Darwin" ]; then
    echo "notarize-macos.sh must run on macOS" >&2
    exit 1
fi

if [ "$#" -lt 1 ]; then
    echo "usage: $0 <path/to/whale.app> [output.zip]" >&2
    exit 1
fi

app=$(cd -- "$(dirname -- "$1")" && pwd)/$(basename -- "$1")
if [ ! -d "$app" ] || [ "${app##*.}" != "app" ]; then
    echo "not an .app bundle: $app" >&2
    exit 1
fi
out=${2:-"dist/$(basename -- "$app" .app)-notarized.zip"}
profile=${WHALE_NOTARY_PROFILE:-whale-notary}

for tool in xcrun codesign ditto stapler spctl; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "missing required tool: $tool" >&2
        exit 1
    fi
done

if ! codesign --verify --deep --strict "$app"; then
    echo "signature verification failed; sign the bundle before notarizing" >&2
    exit 1
fi

details=$(codesign -dv --verbose=4 "$app" 2>&1 || true)
if ! printf '%s\n' "$details" | grep -q "Authority=Developer ID Application"; then
    echo "the bundle is not signed with a Developer ID Application certificate" >&2
    printf '%s\n' "$details" | grep -E "Authority=|Signature=" >&2 || true
    exit 1
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo "[notarize] creating submission archive"
ditto -c -k --keepParent "$app" "$work/submission.zip"

echo "[notarize] submitting (profile: $profile)"
if ! xcrun notarytool submit "$work/submission.zip" \
        --keychain-profile "$profile" --wait --output-format json >"$work/submission.json"; then
    echo "[notarize] submission failed:" >&2
    cat "$work/submission.json" >&2
    exit 1
fi

status=$(sed -n 's/.*"status"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' \
    "$work/submission.json" | head -n 1)
submission_id=$(sed -n 's/.*"id"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' \
    "$work/submission.json" | head -n 1)

if [ "$status" != "Accepted" ]; then
    echo "[notarize] status: ${status:-unknown}" >&2
    if [ -n "$submission_id" ]; then
        echo "[notarize] fetching the notary log for $submission_id" >&2
        xcrun notarytool log "$submission_id" --keychain-profile "$profile" >&2 || true
    fi
    cat "$work/submission.json" >&2
    exit 1
fi
echo "[notarize] accepted (id: ${submission_id:-unknown})"

xcrun stapler staple "$app"
xcrun stapler validate "$app"

mkdir -p "$(dirname -- "$out")"
ditto -c -k --keepParent "$app" "$out"
echo "[notarize] archive: $out"
shasum -a 256 "$out"

if ! spctl -a -vvv -t exec "$app"; then
    echo "[notarize] Gatekeeper assessment failed; test on a clean Mac" >&2
    exit 1
fi
echo "[notarize] Gatekeeper assessment passed"
