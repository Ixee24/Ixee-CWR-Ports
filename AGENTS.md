# AGENTS.md

Project guide for AI agents and contributors working on **Ixee-CWR-Ports** (`port/android-arm64` and `port/poseidonvk`).

## 1. Repository & Branches

- **`origin`**: `git@github.com:Ixee24/Ixee-CWR-Ports.git` (default branch: **`port/android-arm64`**; there is no `main` branch on `origin`).
- **`port/poseidonvk`**: Experimental Vulkan (`PoseidonVK`) bring-up branch on `origin`, forked from `port/android-arm64`.
- **`upstream`**: `https://github.com/BohemiaInteractive/CWR.git` (`upstream/main`) — `port/android-arm64` tracks upstream CWR `3.05` plus the Android port layer.
- Work on `port/android-arm64` for GLES32/port changes, and `port/poseidonvk` for Vulkan backend bring-up, unless explicitly asked otherwise.

## 2. Build & Verification

- **No local Android toolchain:** Android NDK, vcpkg, and Gradle are not installed on this host. Do not attempt local Android builds.
- **Pre-commit check (mandatory):** Run before every commit/push:
  ```bash
  python3 scripts/check_android_port.py
  ```
- **CI verification:** All Android builds run via `.github/workflows/android-build.yml` (`Android CI`), building `PoseidonGame` (`targets "PoseidonGame"` in `android/app/build.gradle`) with `ccache`. Pushes to `port/android-arm64` publish `app-debug.apk` to the `android-latest` GitHub Release (`prerelease: false`, `make_latest: true`); pushes to `port/poseidonvk` upload `poseidonvk-debug-apk` as a workflow artifact.
  - Inspect runs with `gh run list -R Ixee24/Ixee-CWR-Ports`, `gh run watch <id> -R Ixee24/Ixee-CWR-Ports --exit-status`, and `gh run view <id> -R Ixee24/Ixee-CWR-Ports --log`.

## 3. Git, Cadence & Code Quality Rules

- **Monolithic, cohesive commits:** Avoid micro-commits. Batch related fixes, refactors, and docs into cohesive, well-scoped commits so git history stays clean like a human-maintained repository.
- **Burst workflow:** Work in focused, verifiable bursts — implement a coherent slice, run the pre-commit check, push and verify via CI logs, then move to the next slice.
- **Clean, bugless builds:**
  - Fix root causes (lifecycles, state invalidation, JNI/thread safety, edge cases) rather than masking symptoms.
  - Introduce zero new compiler/linker warnings in touched files; inspect CI build logs after every push.
- **Formatting & human-readable code:** Follow `.clang-format` and `.clang-tidy` (`PoseidonGLES32` targets `CXX_STANDARD 20`). Use clear names, concise docstrings on new functions/classes, and comments explaining the non-obvious *why* (not the *what*); preserve existing unrelated comments and docstrings.
- **Anti-slop & strict accuracy:**
  - Do not duplicate logic, add speculative abstractions, or leave dead/unused code.
  - Keep functions small and single-purpose with shallow nesting and early returns.
  - Never claim local NDK/Gradle builds passed or extrapolate unprinted CI/test results; only state file paths, symbols, and CI outcomes you directly observed.

## 4. Current Plans & Priorities

1. **Vulkan (`PoseidonVK`) bring-up (`port/poseidonvk`, active):**
   - **Short-term (add/fix):**
     - Resolve remaining visual bugs: `Single missions` 3D Notebook & `DrawTextFreeType3D` missing text, and sky clouds (`mrak*` `L`/`7`-shaped artifact at specific camera angles).
     - Verify stencil-capable depth (`D24_UNORM_S8_UINT` / `D32_SFLOAT_S8_UINT`), `SamplerFilter::Point`, shadow depth bias, and `UpdateProjection()`.
     - Implement swapchain recreation / resize handling in `EngineVK.cpp`.
   - **When rendering parity is complete (remove/cleanup):**
     - Remove temporary `--dev` draw-dump logging (`DevDumpLine`, `[ED]`/`[FQ]`/`[MAT]`/`[T3D]`) from `EngineVK_Lifecycle.cpp`, `EngineVK_DrawShared.cpp`, and `EngineVK_Queue.cpp`.
     - Keep `--vk-validate` (`AppConfig` / `EngineVK_Lifecycle.cpp`) for future Vulkan 1.3/1.4 experiments (CI validation-layer `.so` fetch stays removed to keep APKs ~25 MB unless needed).
     - Benchmark against `GLES32` and evaluate promoting Vulkan from experimental to default.
2. **GLES32 performance profiling (`port/android-arm64`, paused):** Use `--dev` (`PERF:` frame breakdown exported via Launcher `Export .txt`) on target Android devices to isolate CPU vs GPU/driver bottlenecks in map/gameplay rendering.
3. **Controller & touch UX (planned):** Auto-hide touch controls when a controller is active (re-showing on touch), plus radial menus for utilities/action menu.

## 5. Key Architecture & File Map

| Area | Path(s) | Notes |
| --- | --- | --- |
| CI workflow | `.github/workflows/android-build.yml` | Android SDK/NDK, vcpkg, ccache, keystore restore, APK build & `android-latest` release |
| Gradle / APK config | `android/app/build.gradle`, `android/app/src/main/AndroidManifest.xml` | `PoseidonGame` native build, `signingConfigs.debug` |
| Android launcher UI | `android/app/src/main/java/com/cwr/poseidon/LauncherActivity.java`, `PoseidonSDLActivity.java` | Game-data directory checks, launch flags (`--dev`, etc.), `Export .txt` log export |
| Game entry & boot/perf logs | `apps/cwr/Game/WinMain.cpp` | Android JNI bridge, boot logging, `--dev` `PERF:` frame-time logging |
| OpenGL ES 3.2 backend | `engine/PoseidonGLES32/` | `EngineGLES32*.cpp`, `GLES32BindCache.*`, `Texture*GLES32*` |
| Vulkan backend (`port/poseidonvk`) | `engine/PoseidonVK/` | `EngineVK*.cpp`, `TextBankVK.*`, `Shader*VK*`, VMA + `glslang` |
| Touch input | `engine/Poseidon/Input/AndroidTouch.hpp` | Shared virtual button definitions & touch state |
| Port consistency check | `scripts/check_android_port.py` | Validates Android port invariants before push |

## 6. Known Pitfalls & Rules

1. **Signing consistency:** CI restores the persistent debug keystore from `ANDROID_DEBUG_KEYSTORE_B64`. Never alter `signingConfigs.debug` in `android/app/build.gradle` or overwrite that secret unless intentionally rotating keys (rotating breaks in-place APK updates).
2. **Case sensitivity:** Original CWR Windows assets use mixed casing (e.g. `Fonts/` vs `fonts/`). Keep case-fallback logic intact when touching file/font/texture loaders.
3. **GLES32 state & offscreen rendering:** Be careful with `InvalidatePipelineCache()`, UBO/state caching, and offscreen FBO usage on mobile GPUs in `engine/PoseidonGLES32/`.
