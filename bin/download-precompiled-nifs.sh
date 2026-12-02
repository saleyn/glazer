#!/bin/bash
# Download pre-compiled NIF from the latest GitHub release for the current platform.
#
# Called by Makefile during dependency builds to download gzipped precompiled NIFs.
# By default the release is the latest published GitHub release (not the version
# in src/glazer.app.src). An explicit TAG may be given to pick a specific release.
# If OUTPUT_DIR is not provided, defaults to "$PRIV_DIR" or "priv/".
#
# Usage:
#   ./bin/download-precompiled-nifs.sh [TAG] [OUTPUT_DIR]
#
# Examples:
#   ./bin/download-precompiled-nifs.sh                      # Latest GitHub release, priv/
#   ./bin/download-precompiled-nifs.sh "" ./my-priv         # Latest GitHub release, custom dir
#   ./bin/download-precompiled-nifs.sh 1.2.6                # Specific release tag, priv/
#   ./bin/download-precompiled-nifs.sh 1.2.6 ./priv         # Specific release tag, custom dir
#
# Set GITHUB_TOKEN to authenticate GitHub API requests (higher rate limit).

set -euo pipefail

REPO="${REPO:-saleyn/glazer}"
TAG="${1:-}"
OUTPUT_DIR="${2:-${PRIV_DIR:-priv}}"

# Detect platform
detect_platform() {
    local os arch target

    os=$(uname -s)
    arch=$(uname -m)

    case "$os" in
        Linux)
            case "$arch" in
                x86_64)  target="linux-x86_64"  ;;
                aarch64) target="linux-aarch64" ;;
                *) return 1 ;;
            esac
            ;;
        Darwin)
            case "$arch" in
                arm64)  target="macos-arm64"  ;;
                x86_64) target="macos-x86_64" ;;
                *) return 1 ;;
            esac
            ;;
        MINGW*|MSYS*)
            target="windows-x86_64" ;;
        *)
            return 1 ;;
    esac

    echo "$target"
}

# Authenticated requests get a much higher GitHub API rate limit.
gh_get() {
    local auth=()
    if [ -n "${GITHUB_TOKEN:-}" ]; then
        auth=(-H "Authorization: Bearer $GITHUB_TOKEN")
    fi
    curl -fsSL "${auth[@]}" "$1"
}

# Latest published release by default; a specific tag only when one is given.
if [ -n "$TAG" ]; then
    RELEASE_URL="https://api.github.com/repos/$REPO/releases/tags/$TAG"
else
    RELEASE_URL="https://api.github.com/repos/$REPO/releases/latest"
fi

RELEASE_JSON=$(gh_get "$RELEASE_URL" 2>/dev/null) || {
    echo "Error: Could not fetch release information from $RELEASE_URL" >&2
    exit 1
}

VERSION=$(echo "$RELEASE_JSON" | grep -o '"tag_name": *"[^"]*"' | head -1 | cut -d'"' -f4)
VERSION="${VERSION#v}"

if [ -z "$VERSION" ]; then
    echo "Error: Could not determine release version from $RELEASE_URL" >&2
    exit 1
fi

echo "===> Downloading precompiled NIF for build (release $VERSION)"

# Detect current platform
PLATFORM=$(detect_platform) || {
    echo "===> Unsupported platform" >&2
    exit 1
}

case "$PLATFORM" in
    windows-*) NIF_EXT=".dll" ;;
    *) NIF_EXT=".so" ;;
esac

NIF_DEST="${OUTPUT_DIR}/glazer${NIF_EXT}"

# Check if already exists
if [ -f "$NIF_DEST" ]; then
    echo "===> NIF $NIF_DEST already exists, skipping download"
    exit 0
fi

# NIFs are built per OTP release and named glazer-<platform>-otp<N><ext>.gz.
# A NIF built on OTP N loads on any runtime >= N, so pick the highest N that
# does not exceed the running OTP. If none matches, exit 1 and the Makefile
# builds from source.
RUNNING_OTP=$(erl -noshell -eval 'io:format("~s", [erlang:system_info(otp_release)]), halt().' 2>/dev/null || true)
if ! [[ "$RUNNING_OTP" =~ ^[0-9]+$ ]]; then
    echo "===> Could not determine the running OTP release, not using a precompiled NIF" >&2
    exit 1
fi

NIF_EXT_RE="${NIF_EXT//./\\.}"
ASSET_RE="^glazer-${PLATFORM}-otp([0-9]+)${NIF_EXT_RE}\.gz$"
BEST_OTP=""
DOWNLOAD_URL=""
while IFS= read -r url; do
    name="${url##*/}"
    if [[ "$name" =~ $ASSET_RE ]]; then
        otp="${BASH_REMATCH[1]}"
        if (( otp <= RUNNING_OTP )) && { [ -z "$BEST_OTP" ] || (( otp > BEST_OTP )); }; then
            BEST_OTP="$otp"
            DOWNLOAD_URL="$url"
        fi
    fi
done < <(echo "$RELEASE_JSON" | grep -o '"browser_download_url": *"[^"]*"' | cut -d'"' -f4)

if [ -z "$DOWNLOAD_URL" ]; then
    echo "===> No precompiled NIF for $PLATFORM built for OTP <= $RUNNING_OTP in release $VERSION" >&2
    exit 1
fi

NIF_COMPRESSED="${DOWNLOAD_URL##*/}"
NIF_FILENAME="glazer-${PLATFORM}-otp${BEST_OTP}${NIF_EXT}"
echo "===> Running OTP $RUNNING_OTP, selected $NIF_FILENAME"

mkdir -p "$OUTPUT_DIR"
echo "===> Downloading $NIF_COMPRESSED from $DOWNLOAD_URL"

TEMP_GZ=$(mktemp)
trap "rm -f '$TEMP_GZ'" EXIT

if gh_get "$DOWNLOAD_URL" > "$TEMP_GZ"; then
    if gunzip -c "$TEMP_GZ" > "$NIF_DEST"; then
        echo "===> Successfully downloaded and extracted: $NIF_FILENAME"
        [ "$NIF_EXT" = ".so" ] && chmod +x "$NIF_DEST"
        exit 0
    else
        rm -f "$NIF_DEST"
        echo "===> Failed to extract NIF" >&2
        exit 2
    fi
else
    rm -f "$NIF_DEST"
    echo "===> Failed to download NIF" >&2
    exit 2
fi
