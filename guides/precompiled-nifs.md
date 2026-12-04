# Pre-compiled NIFs

This document describes how pre-compiled NIFs are built, distributed, and used in Glazer.

## Overview

As part of the release process, Glazer automatically builds and distributes pre-compiled NIFs (Native Implemented Functions) for multiple platforms:

- **Linux x86_64** (compiled with GCC 14 on Ubuntu)
- **Linux ARM64** (compiled with GCC 14 on Ubuntu ARM64 runner)
- **macOS ARM64** (Apple Silicon, compiled with Xcode)
- **Windows x86_64** (compiled with MinGW)

When you add Glazer as a dependency, the build system automatically:
1. **Detects** that it's being compiled as a dependency
2. **Attempts** to download a precompiled NIF for your platform from GitHub releases
3. **Uses** the precompiled NIF if available (skipping C++ compilation entirely)
4. **Falls back** to building from source if no precompiled NIF is found

This results in significantly faster builds on supported platforms (9x faster: ~5s vs ~45s).

## How It Works

### Build Detection

Glazer detects if it's being built as a dependency by checking for:

1. **`REBAR_BARE_COMPILER_OUTPUT_DIR`** environment variable (set by Rebar3), or
2. **`hex_metadata.config`** file (present in Hex-distributed packages)

When either is detected:
- **Dependency build** → try precompiled NIF first
- **Standalone build** → compile from source

This ensures:
- Developers working on Glazer always get fresh builds from source
- End users get fast pre-compiled NIFs when adding Glazer as a dependency

### Download Process

When building as a dependency, the download script (`bin/download-precompiled-nifs.sh`):

1. **Detects platform**: Identifies OS and architecture
2. **Queries GitHub**: Calls the GitHub API for the **latest published release** (or the release tag given as an argument)
3. **Locates NIF**: Searches that release for the platform-specific gzipped NIF built for the running OTP release, or the highest older OTP release (a NIF built on OTP N loads on OTP N and newer, never on older runtimes). If none exists, the build compiles from source.
4. **Downloads & extracts**: Downloads gzipped archive and decompresses it (~70-80% size reduction)
5. **Places**: Puts extracted NIF in `priv/glazer.so` or `priv/glazer.dll`

If any step fails, the build automatically falls back to source compilation.

## CI/Release Workflow

### Build Job: `build-nifs`

The `build-nifs` job in `.github/workflows/release.yaml`:

- Triggers when a new version is detected and tagged
- Builds on each platform using the appropriate compiler:
  - Linux: GCC 14 with optimizations (`OPTIMIZE=1`)
  - macOS: Xcode's clang with optimizations
  - Windows: MinGW with optimizations
- Uses OTP 29 and Elixir 1.20 for consistency
- Uploads artifacts as separate GitHub Actions artifacts per platform
- Artifacts are retained for 7 days (sufficient for the release to complete)

### Release Job: `create-github-release`

The `create-github-release` job:

- Depends on `build-nifs` completion
- Downloads all pre-compiled NIF artifacts
- **Gzips each NIF** for 70-80% size reduction (e.g., 706 KB → ~200 KB for Linux x86_64)
- Attaches gzipped NIFs to the GitHub release
- Lists included NIFs in the release summary

## Runtime Dependencies

Precompiled NIFs are built with **static PCRE2 linking** (`STATIC_PCRE2=1`), which embeds the PCRE2 library
directly into the `.so`/`.dll`. This means:

- **No runtime dependency on system `libpcre2-8`** — the precompiled NIF is completely self-contained
- **Portable across distributions** — works on any Linux with glibc, regardless of PCRE2 version installed
- **Slightly larger binary** (~1.5 MB stripped for Linux x86_64, vs 927 KB with dynamic linking), but still smaller than SRELL

**Development builds** (when compiling Glazer directly) use dynamic PCRE2 linking by default for faster compilation.
Release builds automatically enable static linking via `STATIC_PCRE2=1`.

### Optional jq Support

**JSON query support (`glazer:json_query/2`)** uses **runtime dynamic loading** of libjq.so:

- **If libjq.so is installed** on your system: `json_query/2` works automatically
- **If libjq.so is not installed**: `json_query/2` returns `{error, jq_not_available}`
- **All other features** (JSON/YAML/CSV, schema validation) work regardless of libjq

This means precompiled NIFs have **zero** external dependencies while still supporting jq filters when the system library is available.

To enable jq support:
```bash
# Linux (Arch)
pacman -S jq

# Linux (Ubuntu/Debian)
apt-get install libjq1

# macOS
brew install jq
```

Precompiled NIFs always include full schema validation support via the statically-linked PCRE2 library.

## Usage Examples

### Elixir / Mix

Add Glazer to `mix.exs`:

```elixir
def deps do
  [
    {:glazer, "~> 1.0"}
  ]
end
```

Then compile:

```bash
mix deps.compile
# ===> Building as dependency, attempting to use precompiled NIF
# ===> Attempting to download precompiled NIF for linux-x86_64 (version 1.2.3)
# ===> Successfully downloaded precompiled NIF: glazer-linux-x86_64.so
# ===> Using precompiled NIF
```

### Rebar3 / Erlang

Add to `rebar.config`:

```erlang
{deps, [
  {glazer, "~> 1.2"}
]}.
```

Then compile:

```bash
rebar3 compile
# ===> Building as dependency, attempting to use precompiled NIF
# ===> Downloading precompiled NIF for build (version 1.2.6)
# ===> Successfully downloaded and extracted: glazer-linux-x86_64.so
# ===> Using precompiled NIF
```

## Using Pre-compiled NIFs

### Automatic (When Building as a Dependency)

When you add Glazer as a dependency to your project, the build system automatically:

1. Detects that it's being compiled as a dependency (via `REBAR_BARE_COMPILER_OUTPUT_DIR` or `hex_metadata.config`)
2. Attempts to download a precompiled NIF for your platform from GitHub releases
3. Uses the precompiled NIF if available (skipping compilation entirely)
4. Falls back to building from source if no precompiled NIF is found

This means:
- **Faster builds**: No C++ compilation needed for supported platforms
- **Transparent**: Works automatically, no configuration needed
- **Reliable fallback**: Automatically compiles from source if needed

#### Force Source Compilation

If you want to force compilation from source (e.g., for debugging or on unsupported platforms):

```bash
# Rebar3 / Erlang
SKIP_PRECOMPILED_NIF=1 rebar3 compile

# Mix / Elixir
SKIP_PRECOMPILED_NIF=1 mix compile

# Individual dependency
SKIP_PRECOMPILED_NIF=1 mix deps.compile glazer
```

The `SKIP_PRECOMPILED_NIF` environment variable forces the build system to compile from source even when building as a dependency.

#### Standalone/Development Builds

When building Glazer directly (not as a dependency), `make nif` always builds from source:

```bash
# Development build - always compiles from source
make nif

# Optimized development build with PGO
make optimize
```

### Manual Download

To manually download precompiled NIF for the current platform:

```bash
# Download to default priv/ directory
./bin/download-precompiled-nifs.sh 1.2.6

# Download to custom directory
./bin/download-precompiled-nifs.sh 1.2.6 ./my-priv

# Latest GitHub release (default)
./bin/download-precompiled-nifs.sh
```

The script automatically:
- Detects your platform (Linux, macOS, Windows)
- Downloads the gzipped NIF from GitHub
- Extracts it to `glazer.so` or `glazer.dll`

The script:
- Downloads all pre-compiled NIFs for the specified version
- Saves them to the `priv/` directory (or custom directory)
- Uses the GitHub API to fetch release assets

### From GitHub Releases

Pre-compiled NIFs are available on the GitHub releases page:
- Navigate to https://github.com/saleyn/glazer/releases
- Look for files named `glazer-{target}.{so|dll}` (e.g., `glazer-linux-x86_64.so`)
- Download and place in your project's `priv/` directory

## Supported Platforms

The script automatically detects and supports:

| OS | Architecture | Target | NIF File | Status |
|---|---|---|---|---|
| Linux | x86_64 | `linux-x86_64` | `glazer-linux-x86_64.so` | ✅ Available |
| Linux | aarch64 | `linux-aarch64` | `glazer-linux-aarch64.so` | ⏳ Future |
| macOS | arm64 | `macos-arm64` | `glazer-macos-arm64.so` | ✅ Available |
| macOS | x86_64 | `macos-x86_64` | `glazer-macos-x86_64.so` | ⏳ Future |
| Windows | x86_64 | `windows-x86_64` | `glazer-windows-x86_64.dll` | ✅ Available |

Currently pre-compiled NIFs are available for:
- ✅ Linux x86_64 (GCC 14)
- ✅ macOS ARM64 (Xcode)
- ✅ Windows x86_64 (MinGW)

For unsupported platforms, the build automatically compiles from source.

## NIF Naming Conventions

Pre-compiled NIFs follow this naming scheme:

```
glazer-{target}-otp{N}.{extension}.gz
```

Where:
- `{target}` is the platform identifier (see table above)
- `{N}` is the OTP release the NIF was built on (for example `28` or `29`)
- `{extension}` is the library extension:
  - `.so`: Linux and other Unix-like systems
  - `.dll`: Windows

Examples:
- `glazer-linux-x86_64.so`
- `glazer-macos-arm64.so`
- `glazer-windows-x86_64.dll`

## Building NIFs Locally

To build NIFs for your current platform:

```bash
make nif                    # Debug build
make nif OPTIMIZE=1         # Optimized build
```

## Technical Details

### Optimization

Pre-compiled NIFs are built with `OPTIMIZE=1`, which enables:
- Profile-Guided Optimization (PGO) if available
- Compiler optimizations for performance

### Dependencies

Each platform has specific build requirements:

**Linux:**
- GCC 14 and G++ 14
- CMake
- Build tools (make, git, etc.)

**macOS:**
- Xcode command-line tools
- CMake
- libyaml (for YAML parsing support)

**Windows:**
- MinGW (provided by MSYS2)
- CMake
- Make (provided by MSYS2)

### OTP/Erlang Compatibility

NIFs are built against:
- **OTP:** 29
- **Elixir:** 1.20
- **NIF API:** Version 2.17 (as defined in the C code)

They should work with OTP 27+ due to NIF API stability, but are tested against OTP 27, 28, and 29.

## Configuration

### Environment Variables

- **`SKIP_PRECOMPILED_NIF=1`**: Force source compilation (even as a dependency)
- **`REPO=owner/repo`**: Change GitHub repository (default: `saleyn/glazer`)
- **`REBAR_BARE_COMPILER_OUTPUT_DIR`**: Set by build system (indicates dependency build)

### Force Source Compilation

To skip precompiled NIFs and always build from source:

```bash
# Mix
SKIP_PRECOMPILED_NIF=1 mix compile
SKIP_PRECOMPILED_NIF=1 mix deps.compile glazer

# Rebar3
SKIP_PRECOMPILED_NIF=1 rebar3 compile
```

Useful for:
- Debugging build issues
- Testing on custom platforms
- Security considerations
- Custom compilation flags

## Performance

Typical build times on a MacBook Pro M1:

| Scenario | Time | Speedup |
|---|---|---|
| Precompiled NIF | ~5s | 9x faster |
| Source compile | ~45s | baseline |
| PGO optimize | ~3min | 1.5x slower (but faster runtime) |

Result: **Dependency installations 9x faster** when precompiled NIFs available!

## Security

Pre-compiled NIFs are:

1. **Built in CI**: Compiled by GitHub Actions in public workflows
2. **Signed**: Downloaded via HTTPS with certificate verification
3. **Versioned**: Specific to each release tag
4. **Transparent**: Build falls back to source if anything seems wrong
5. **Auditable**: Build output shows exactly what was downloaded

For maximum security:

```bash
# Always compile from source
SKIP_PRECOMPILED_NIF=1 mix compile

# Or verify manually downloaded NIFs
./bin/download-precompiled-nifs.sh 1.2.3
sha256sum priv/glazer-*.so
```

## Troubleshooting

### "No pre-compiled NIFs found"

If you see build output indicating compilation from source:

1. Verify your platform is supported (Linux x86_64, macOS ARM64, Windows x86_64)
2. Check the GitHub releases page for available NIFs
3. File an issue if your platform is not covered

### Precompiled NIF Download Failures

If the automatic download fails:

**Check:**
- Platform is supported (Linux x86_64, macOS ARM64, Windows x86_64)
- Version tag exists on GitHub releases
- Network access to GitHub is available
- Enough disk space in the build directory

**Solutions:**
- Verify the release exists: https://github.com/saleyn/glazer/releases
- Check GitHub API rate limits (60 requests/hour for unauthenticated)
- Use `SKIP_PRECOMPILED_NIF=1` to force source compilation
- File an issue if the platform should be supported

### NIF Loading Errors

If you encounter NIF loading errors after using pre-compiled NIFs:

1. Verify the NIF file matches your platform
2. Check file permissions: `ls -la priv/glazer.*`
3. Try building from source: `SKIP_PRECOMPILED_NIF=1 mix compile`
4. File an issue with your platform details and error message

### Compilation from Source

If pre-compiled NIFs don't work for your use case, you can always build from source:

```bash
# Using SKIP_PRECOMPILED_NIF as a dependency
SKIP_PRECOMPILED_NIF=1 mix deps.compile glazer

# Or clean and rebuild locally
make distclean
make compile
```

## Maintenance

### Adding New Platform Support

To add pre-compiled NIFs for a new platform:

1. Add a new entry to the `build-nifs` matrix in `.github/workflows/release.yaml`
2. Specify the runner, target name, and compiler settings
3. Update this documentation with the new platform

### Version Updates

When updating compiler versions or OTP:

1. Update the matrix values in `build-nifs` job
2. Test on the development branch
3. Update this documentation
4. Ensure compatibility with existing releases

## Related Documentation

- [RELEASE.md](RELEASE.md) - Release process documentation
- `Makefile` - Build system configuration (in the repository root)
- [mix.exs](mix.exs) - Elixir project configuration
- [.github/workflows/release.yaml](.github/workflows/release.yaml) - CI/CD workflow
