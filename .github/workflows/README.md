# GitHub Workflows

This directory contains the CI/CD workflows for the Glazer project.

## Workflows

### `erlang.yaml` - Build and Test

**Triggers:**
- Pushes to `main` branch
- Pull requests to `main` branch

**Matrix:**
- **Linux**: Ubuntu with GCC 12, GCC 14, and Clang 19
- **macOS**: macOS latest with Xcode
- **Windows**: Windows Server 2022 with MinGW

**OTP versions:** 27, 28, 29
**Elixir version:** 1.20

**Jobs:**
1. **linux** - Compile, test, and benchmark on Linux with multiple compilers
2. **macOS** - Compile, test, and benchmark on macOS
3. **windows** - Compile, test, and benchmark on Windows

**Steps per job:**
- Setup build environment
- Install Erlang/OTP
- Build NIF and compile
- Run tests (eunit)
- Run memory sanitizer checks
- Run benchmarks
- Output benchmark summary

### `release.yaml` - Tag and Release

**Triggers:**
- Successful completion of the `build` workflow for a push to `main`. Merging a
  pull request triggers this through the push, so the release waits for the build.
  Failed builds and pull request builds do not release.
- Manual dispatch (workflow_dispatch), which releases the commit it was started on.
  It does not wait for the build, so check the build status before using it.

**Jobs:**

1. **detect** - Detect new untagged version
   - Reads version from `src/glazer.app.src`
   - Checks if version is already tagged
   - Outputs version and commit hash

2. **build-nifs** - Build pre-compiled NIFs (runs in parallel, 4 platforms)
   - **Linux x86_64**: Ubuntu + GCC 14
   - **Linux ARM64**: Ubuntu ARM64 + GCC 14 (native runner, PGO-optimized)
   - **macOS ARM64**: macOS + Xcode
   - **Windows x86_64**: Windows + MinGW
   - Builds with `OPTIMIZE=1` for performance
   - Uploads artifacts per-platform (7-day retention)

3. **create-tag** - Create and push git tag
   - Creates git tag with version
   - Pushes tag to repository using RELEASE_PAT secret

4. **create-github-release** - Create GitHub release
   - Downloads pre-compiled NIFs from build-nifs
   - Extracts changelog from CHANGELOG.md
   - Creates release on GitHub with NIFs attached
   - Outputs summary showing included NIFs

5. **publish-to-hex** - Publish to Hex.pm
   - Publishes package to Hex.pm
   - Handles version replacement if published within 1 hour
   - Retires old versions (keeps 5 most recent)

## Environment Variables

### In `release.yaml`

- `KEEP_RELEASES`: Number of releases to keep active (default: 5)

### In `erlang.yaml`

- `OTP_LATEST`: Latest OTP version for reference (29)
- `JOBS`: Parallel build jobs (auto-detected per platform)
- `OPTIMIZE`: Controls optimization level (can be overridden)

## Secrets Required

For the release workflow to function, configure these secrets:

- **RELEASE_PAT**: GitHub Personal Access Token for pushing tags
  - Required permissions: `public_repo`, `repo:status`
  - Used in `create-tag` job

- **HEX_API_KEY**: Hex.pm API key for publishing
  - Required permissions: package publish
  - Used in `publish-to-hex` job

## Artifact Flow

```
erlang.yaml (main branch)
├─ Runs tests on all platforms
└─ No artifacts uploaded

release.yaml (triggered on new version)
├─ detect: Check for new version
├─ build-nifs: Build 4 platform-specific NIFs (in parallel)
│  ├─ linux-x86_64: glazer-linux-x86_64.so
│  ├─ linux-aarch64: glazer-linux-aarch64.so
│  ├─ macos-arm64: glazer-macos-arm64.so
│  └─ windows-x86_64: glazer-windows-x86_64.dll
├─ create-tag: Tag commit with version
├─ create-github-release:
│  ├─ Download all NIF artifacts
│  ├─ Gzip each NIF
│  └─ Attach to GitHub release
└─ publish-to-hex: Push to Hex.pm
```

## NIF Artifact Details

**Build job artifacts:**
- Name: `nif-{target}` (e.g., `nif-linux-x86_64`)
- Location: GitHub Actions artifacts storage
- Retention: 7 days (sufficient for release to complete)
- Purpose: Intermediate transfer from build job to release job

**Release attachments:**
- Files: `glazer-{target}.{so|dll}` (e.g., `glazer-linux-x86_64.so`)
- Location: GitHub Release page (permanent)
- Purpose: Distribution channel for users

## Debugging

### View workflow run

1. Navigate to: Actions tab → Choose workflow → Click run
2. View job details and logs
3. Download artifacts (if available and not expired)

### Rerun workflow

1. Actions tab → Choose workflow run
2. "Re-run jobs" or "Re-run all jobs"
3. View new run

### View artifacts

**For build jobs (7-day retention):**
- During workflow run: Actions tab → Run → Download artifacts
- After expiration: Not available (but NIFs are in release)

**For releases (permanent):**
- GitHub Releases page
- API: https://api.github.com/repos/saleyn/glazer/releases/latest

## Common Issues

### Release not triggering

**Check:**
- Build workflow must complete successfully first
- Version in `src/glazer.app.src` must not be tagged
- RELEASE_PAT secret must be configured

**Fix:**
- Trigger manually: Actions → release workflow → Run workflow

### NIF build fails

**Check:**
- Platform-specific build errors in job logs
- Required tools installed (GCC, CMake, Make, etc.)

**Common causes:**
- Missing compiler (e.g., GCC 14 not available)
- Build tools not installed
- libyaml missing on macOS

### Hex.pm publish fails

**Check:**
- HEX_API_KEY secret configured correctly
- Package already published (use replace flag)
- Network access to hex.pm

**View logs:**
- Actions → publish-to-hex job → Logs

## Performance Notes

- **Linux builds:** ~5-8 minutes per OTP version (3 compilers)
- **macOS builds:** ~5-7 minutes
- **Windows builds:** ~6-8 minutes
- **NIF builds:** ~3-5 minutes per platform (parallel, so ~5 total)
- **Full release:** ~15-20 minutes from detect to publish

## Adding New Platforms

To add pre-compiled NIFs for a new platform:

1. Edit `build-nifs` matrix in `release.yaml`
2. Add new entry with:
   - `target`: Platform identifier (e.g., `linux-aarch64`)
   - `runner`: GitHub Actions runner name
   - `compiler-cc`, `compiler-cxx`: Compiler binaries
3. Update `PRECOMPILED_NIFS.md` with new platform
4. Test on a development branch

Example:
```yaml
- target: linux-aarch64
  runner: ubuntu-latest  # or custom runner
  compiler-cc: aarch64-linux-gnu-gcc
  compiler-cxx: aarch64-linux-gnu-g++
```

## References

- [GitHub Actions Documentation](https://docs.github.com/en/actions)
- [Workflow syntax](https://docs.github.com/en/actions/using-workflows/workflow-syntax-for-github-actions)
- [Artifacts](https://docs.github.com/en/actions/using-workflows/storing-workflow-data-as-artifacts)
- [Triggers](https://docs.github.com/en/actions/using-workflows/events-that-trigger-workflows)
- [Pre-compiled NIFs Guide](../guides/precompiled-nifs.md)
