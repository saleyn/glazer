#!/bin/bash
# Download pre-compiled NIFs from GitHub releases.
#
# This script has two modes:
#
# 1. MANUAL MODE (for users)
#    Downloads all pre-compiled NIFs for a version
#    Usage: ./bin/download-precompiled-nifs.sh [VERSION] [OUTPUT_DIR]
#
# 2. BUILD MODE (called by Makefile during dependency build)
#    Downloads only the NIF for the current platform
#    Usage: bash ./bin/download-precompiled-nifs.sh --build-mode [VERSION]
#
# Examples:
#   ./bin/download-precompiled-nifs.sh                           # Latest, all NIFs
#   ./bin/download-precompiled-nifs.sh 1.2.3 ./priv              # Specific version
#   bash ./bin/download-precompiled-nifs.sh --build-mode 1.2.3   # Build mode

set -euo pipefail

REPO="${REPO:-saleyn/glazer}"
BUILD_MODE=0
VERSION=""
OUTPUT_DIR="priv"

# Parse arguments
if [ "${1:-}" = "--build-mode" ]; then
    BUILD_MODE=1
    VERSION="${2:-}"
    OUTPUT_DIR="${PRIV_DIR:-.}"
else
    VERSION="${1:-latest}"
    OUTPUT_DIR="${2:-priv}"
fi

# Detect platform (for build mode)
detect_platform() {
    local os arch target

    os=$(uname -s)
    arch=$(uname -m)

    case "$os" in
        Linux)
            case "$arch" in
                x86_64)  target="linux-x86_64" ;;
                aarch64) target="linux-aarch64" ;;
                *) return 1 ;;
            esac
            ;;
        Darwin)
            case "$arch" in
                arm64) target="macos-arm64" ;;
                x86_64) target="macos-x86_64" ;;
                *) return 1 ;;
            esac
            ;;
        MINGW*|MSYS*)
            target="windows-x86_64"
            ;;
        *)
            return 1
            ;;
    esac

    echo "$target"
}

# If no version specified in build mode, detect from glazer.app.src
if [ $BUILD_MODE -eq 1 ] && [ -z "$VERSION" ]; then
    for path in src/glazer.app.src ../src/glazer.app.src ../../src/glazer.app.src; do
        if [ -f "$path" ]; then
            VERSION=$(sed -nE 's/.*\{vsn,\s*"([^"]+)".*/\1/p' "$path" | head -n1)
            break
        fi
    done
fi

if [ -z "$VERSION" ]; then
    echo "Error: Could not determine version" >&2
    return 2 2>/dev/null || exit 2
fi

if [ $BUILD_MODE -eq 1 ]; then
    echo "===> Downloading precompiled NIF for build (version $VERSION)"
else
    echo "Downloading pre-compiled NIFs for version: $VERSION"
    echo "Repository: $REPO"
    echo "Output directory: $OUTPUT_DIR"
fi

# Resolve 'latest' to actual version (manual mode only)
if [ $BUILD_MODE -eq 0 ] && [ "$VERSION" = "latest" ]; then
    echo "Resolving latest release..."
    RELEASE_JSON=$(curl -fsSL "https://api.github.com/repos/$REPO/releases/latest")
    VERSION=$(echo "$RELEASE_JSON" | jq -r '.tag_name')
    echo "Latest version: $VERSION"
fi

# Fetch release information
RELEASE_JSON=$(curl -fsSL "https://api.github.com/repos/$REPO/releases/tags/$VERSION" 2>/dev/null) || {
    echo "Error: Could not fetch release information from GitHub" >&2
    return 1 2>/dev/null || exit 1
}

if [ $BUILD_MODE -eq 1 ]; then
    # Build mode: download only the NIF for current platform
    PLATFORM=$(detect_platform) || {
        echo "===> Unsupported platform" >&2
        return 1 2>/dev/null || exit 1
    }

    case "$PLATFORM" in
        windows-*) NIF_EXT=".dll" ;;
        *) NIF_EXT=".so" ;;
    esac

    NIF_FILENAME="glazer-${PLATFORM}${NIF_EXT}"
    NIF_DEST="${OUTPUT_DIR}/glazer${NIF_EXT}"

    # Check if already exists
    if [ -f "$NIF_DEST" ]; then
        echo "===> NIF already exists, skipping download"
        return 0 2>/dev/null || exit 0
    fi

    # Find download URL
    DOWNLOAD_URL=$(echo "$RELEASE_JSON" | grep -o "\"browser_download_url\": \"[^\"]*$NIF_FILENAME\"" | head -1 | cut -d'"' -f4) || {
        echo "===> No precompiled NIF found for $PLATFORM" >&2
        return 1 2>/dev/null || exit 1
    }

    if [ -z "$DOWNLOAD_URL" ]; then
        echo "===> No precompiled NIF found for $PLATFORM" >&2
        return 1 2>/dev/null || exit 1
    fi

    mkdir -p "$OUTPUT_DIR"
    echo "===> Downloading $NIF_FILENAME"

    if curl -fsSL -o "$NIF_DEST" "$DOWNLOAD_URL"; then
        echo "===> Successfully downloaded: $NIF_FILENAME"
        [ "$NIF_EXT" = ".so" ] && chmod +x "$NIF_DEST"
        return 0 2>/dev/null || exit 0
    else
        rm -f "$NIF_DEST"
        echo "===> Failed to download NIF" >&2
        return 2 2>/dev/null || exit 2
    fi
else
    # Manual mode: download all NIFs for the version
    DOWNLOAD_URLS=$(echo "$RELEASE_JSON" | grep -o "\"browser_download_url\": \"[^\"]*glazer.*\\.\(so\|dll\)\"" | cut -d'"' -f4)

    if [ -z "$DOWNLOAD_URLS" ]; then
        echo "Error: No pre-compiled NIFs found for version $VERSION" >&2
        exit 1
    fi

    echo "Found pre-compiled NIFs:"
    echo "$DOWNLOAD_URLS" | while read -r url; do
        echo "  - $(basename "$url")"
    done

    mkdir -p "$OUTPUT_DIR"

    TEMP_DIR=$(mktemp -d)
    trap "rm -rf '$TEMP_DIR'" EXIT

    echo "Downloading NIFs..."
    echo "$DOWNLOAD_URLS" | while read -r url; do
        filename=$(basename "$url")
        echo "  Downloading $filename..."
        curl -fsSL -o "$TEMP_DIR/$filename" "$url"
        cp "$TEMP_DIR/$filename" "$OUTPUT_DIR/$filename"
        echo "  ✓ $filename"
    done

    echo ""
    echo "Successfully downloaded pre-compiled NIFs to $OUTPUT_DIR"
    ls -lh "$OUTPUT_DIR"/glazer.*
fi
