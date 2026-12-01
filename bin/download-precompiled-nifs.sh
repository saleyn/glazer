#!/bin/bash
# Download pre-compiled NIF from GitHub release for the current platform.
#
# Called by Makefile during dependency builds to download gzipped precompiled NIFs.
# If VERSION is not provided, detects it from src/glazer.app.src.
# If OUTPUT_DIR is not provided, defaults to "priv/".
#
# Usage:
#   ./bin/download-precompiled-nifs.sh [VERSION] [OUTPUT_DIR]
#
# Examples:
#   ./bin/download-precompiled-nifs.sh 1.2.6                # Detect dir, use specific version
#   ./bin/download-precompiled-nifs.sh 1.2.6 ./priv         # Explicit version and directory
#   ./bin/download-precompiled-nifs.sh                      # Auto-detect version and use priv/

set -euo pipefail

REPO="${REPO:-saleyn/glazer}"
VERSION="${1:-}"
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

# If no version specified, detect from glazer.app.src
if [ -z "$VERSION" ]; then
    for path in src/glazer.app.src ../src/glazer.app.src ../../src/glazer.app.src; do
        if [ -f "$path" ]; then
            VERSION=$(sed -nE 's/.*\{vsn,\s*"([^"]+)".*/\1/p' "$path" | head -n1)
            break
        fi
    done
fi

if [ -z "$VERSION" ]; then
    echo "Error: Could not determine version" >&2
    exit 2
fi

echo "===> Downloading precompiled NIF for build (version $VERSION)"

# Fetch release information
RELEASE_JSON=$(curl -fsSL "https://api.github.com/repos/$REPO/releases/tags/$VERSION" 2>/dev/null) || {
    # If version not found on GitHub, try to get latest from Hex.pm
    echo "===> Version $VERSION not found on GitHub, fetching latest from Hex.pm" >&2
    HEX_VERSION=$(curl -fsSL "https://hex.pm/api/packages/glazer" 2>/dev/null | grep -o '"version":"[^"]*"' | head -1 | cut -d'"' -f4) || {
        echo "Error: Could not fetch latest version from Hex.pm" >&2
        exit 1
    }
    if [ -z "$HEX_VERSION" ]; then
        echo "Error: Could not determine latest version from Hex.pm" >&2
        exit 1
    fi
    echo "===> Using latest hex.pm version: $HEX_VERSION"
    VERSION="$HEX_VERSION"
    RELEASE_JSON=$(curl -fsSL "https://api.github.com/repos/$REPO/releases/tags/$VERSION" 2>/dev/null) || {
        echo "Error: Could not fetch release information from GitHub for version $VERSION" >&2
        exit 1
    }
}

# Detect current platform
PLATFORM=$(detect_platform) || {
    echo "===> Unsupported platform" >&2
    exit 1
}

case "$PLATFORM" in
    windows-*) NIF_EXT=".dll" ;;
    *) NIF_EXT=".so" ;;
esac

NIF_FILENAME="glazer-${PLATFORM}${NIF_EXT}"
NIF_COMPRESSED="${NIF_FILENAME}.gz"
NIF_DEST="${OUTPUT_DIR}/glazer${NIF_EXT}"

# Check if already exists
if [ -f "$NIF_DEST" ]; then
    echo "===> NIF $($NIF_DEST) already exists, skipping download"
    exit 0
fi

# Find download URL for gzipped NIF
DOWNLOAD_URL=$(echo "$RELEASE_JSON" | grep -o "\"browser_download_url\": \"[^\"]*${NIF_COMPRESSED}\"" | head -1 | cut -d'"' -f4) || {
    echo "===> No precompiled NIF found for $PLATFORM" >&2
    exit 1
}

if [ -z "$DOWNLOAD_URL" ]; then
    echo "===> No precompiled NIF found for $PLATFORM" >&2
    exit 1
fi

mkdir -p "$OUTPUT_DIR"
echo "===> Downloading $NIF_COMPRESSED from $(DOWNLOAD_URL)"

TEMP_GZ=$(mktemp)
trap "rm -f '$TEMP_GZ'" EXIT

if curl -fsSL -o "$TEMP_GZ" "$DOWNLOAD_URL"; then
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
