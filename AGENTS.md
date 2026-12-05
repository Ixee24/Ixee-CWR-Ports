# AGENTS.md

Project guide for AI agents and contributors working on **Ixee-CWR-Ports** (`port/android-arm64`).

## 1. Repository & Branches

- **`origin`**: `git@github.com:Ixee24/Ixee-CWR-Ports.git`
  - Default branch: **`port/android-arm64`** (there is no `main` branch on `origin`).
- **`upstream`**: `https://github.com/BohemiaInteractive/CWR.git` (`upstream/main`)
  - `port/android-arm64` currently tracks upstream CWR `3.05` plus the Android port layer.
- Always work on `port/android-arm64` unless explicitly asked to create a separate branch.

## 2. Build & Verification

- **No local Android NDK / vcpkg / Gradle toolchain is installed on this host.** Do not waste time trying to run `gradle` or Android NDK builds locally.
- **Pre-commit check (mandatory):** Run before every commit/push:
  ```bash
  python3 scripts/check_android_port.py
  ```
- **CI verification:** All Android builds run on GitHub Actions via `.github/workflows/android-build.yml` (`Android CI`).
  - Use `gh run list -R Ixee24/Ixee-CWR-Ports`, `gh run watch <id> -R Ixee24/Ixee-CWR-Ports --exit-status`, and `gh run view <id> -R Ixee24/Ixee-CWR-Ports --log` to inspect CI status and logs.
  - CI builds only the `PoseidonGame` CMake target (`targets "PoseidonGame"` in `android/app/build.gradle`) with `ccache`.
  - CI restores a persistent debug keystore from GitHub Secret `ANDROID_DEBUG_KEYSTORE_B64` so `app-debug.apk` keeps the exact same signing certificate across builds (required for in-place Android updates).
  - Successful pushes to `port/android-arm64` publish `app-debug.apk` to the `android-latest` GitHub Release (`prerelease: false`, `make_latest: true`).

## 3. Git & Commit Hygiene

- **No micro-commits.** Batch related fixes, refactors, and docs into cohesive, well-scoped commits so git history stays clean and readable.
- **Keep `scripts/check_android_port.py` passing** on every commit.

## 4. Key Architecture & File Map

| Area | Path(s) | Notes |
| --- | --- | --- |
| CI workflow | `.github/workflows/android-build.yml` | Android SDK/NDK, vcpkg, ccache, keystore restore, APK build & `android-latest` release |
| Gradle / APK config | `android/app/build.gradle`, `android/app/src/main/AndroidManifest.xml` | `PoseidonGame` native build, `signingConfigs.debug` |
| Android launcher UI | `android/app/src/main/java/com/cwr/poseidon/LauncherActivity.java`, `PoseidonSDLActivity.java` | Game-data directory checks, launch flags (`--dev`, etc.), `Export .txt` log export |
| Game entry & boot/perf logs | `apps/cwr/Game/WinMain.cpp` | Android JNI bridge, boot logging, `--dev` `PERF:` frame-time logging |
| OpenGL ES 3.2 backend | `engine/PoseidonGLES32/` | `EngineGLES32*.cpp`, `GLES32BindCache.*`, `Texture*GLES32*` |
| Touch input | `engine/Poseidon/Input/AndroidTouch.hpp` | Shared virtual button definitions & touch state |
| Port consistency check | `scripts/check_android_port.py` | Validates Android port invariants before push |

## 5. Known Pitfalls & Rules

1. **Signing consistency:** Never alter `signingConfigs.debug` in `android/app/build.gradle` or overwrite `ANDROID_DEBUG_KEYSTORE_B64` unless intentionally rotating keys (rotating breaks in-place APK upgrades on user devices).
2. **Case sensitivity:** Original CWR Windows assets use mixed casing (e.g. `Fonts/` vs `fonts/`). Keep case-fallback logic intact when touching file/font/texture loaders.
3. **GLES32 / Android rendering:** Android uses `PoseidonGLES32` (`engine/PoseidonGLES32/`), compiled with `CXX_STANDARD 20`. Be careful with `InvalidatePipelineCache()`, UBO/state caching, and offscreen FBO usage on mobile GPUs.
4. **Performance diagnostics:** Launching with `--dev` enables `PERF:` frame breakdown logging, which users can export directly from the launcher via `Export .txt`.
