# win64 deployment layout — what sits next to `monado-service.exe`

The layout a working Windows install should have, where each file comes from, and how
Windows finds them. `build-driver.ps1 -Install` makes this layout; checked against such an
install on 2026-12-24, and `monado-service.exe` runs from it.

## The layout (install tree)

```
<install>\                      (CMAKE_INSTALL_PREFIX, e.g. C:\psvr2-driverkit\install-win)
├── openxr_monado.json          the runtime manifest (registry/env points HERE)
├── bin\
│   ├── monado-service.exe      the runtime service (out-of-process; winbuild.html)
│   ├── headset-visibility.exe  shows the headset's display to Windows on NVIDIA cards (the app starts it)
│   ├── openxr_monado.dll       the OpenXR runtime library (what apps load)
│   ├── onnxruntime.dll         ONNX Runtime 1.32.0 (hand tracking; loaded at runtime)
│   ├── onnxruntime_providers_shared.dll   (comes with it)
│   ├── libusb-1.0.dll, hidapi.dll         the headset and the controllers
│   ├── vulkan-1.dll            Vulkan loader, from vcpkg
│   ├── ceres.dll, opencv_*.dll and what they need, from vcpkg
│   └── monado-cli.exe, monado-gui.exe
└── steamvr-monado-psvr2\       only with -SteamVRPlugin, and two more programs in bin\: steamvr-plugin.md
```

The Visual C++ runtime isn't in it: Windows needs "Microsoft Visual C++ 2015-2022
Redistributable (x64)".

Plus, **not** side-by-side (user data, not program files):

```
%LOCALAPPDATA%\monado\hand-tracking-models\
    grayscale_detection_160x160.onnx      Mercury (downloaded, SHA-pinned)
    grayscale_keypoint_jan18.onnx         Mercury (downloaded, SHA-pinned)
    hand_landmarks_detector.onnx          MediaPipe (from models/mediapipe)
    gesture_embedder.onnx                 MediaPipe
    canned_gesture_classifier.onnx        MediaPipe
    backbone.onnx, fusion_*.onnx, regressor_*.onnx,
    skeleton_encoder.onnx, skinning_reference.onnx, temporal_step.onnx
                                         UmeTrack (from models/umetrack, CC BY-NC 4.0)
```

The model directory is the driver's own Windows lookup path:
`u_file_get_hand_tracking_models_dir` under `%LOCALAPPDATA%`
(`monado/src/xrt/auxiliary/util/u_file.c`, Windows branch — T3's seam; the Linux side
uses the `$XDG_DATA_HOME` counterpart, which `build-driver.sh` fills the same way).
`build-driver.ps1`'s model-deployment step fills it. **Note the brief's shorthand
"model dirs side by side" is corrected here to the driver's actual lookup path** —
placing `.onnx` files next to the exe would not be found.

## Where each file comes from

| File | Source | Notes |
|---|---|---|
| `monado-service.exe`, `openxr_monado.dll`, manifest | Monado build tree → `cmake --build build --target install` | The Windows install branch of `monado/cmake/MonadoOpenXRRuntime.cmake:145-170` installs the manifest into the install folder itself, and the runtime target **and** `$<TARGET_RUNTIME_DLLS:${target}>` (the runtime DLLs CMake knows about) into `CMAKE_INSTALL_BINDIR` — the comment there notes this is preferred over `RUNTIME_DEPENDENCY_SETS`, which tends to drag in system DLLs. |
| `onnxruntime.dll` (+ `_providers_shared.dll`) | ONNX Runtime **release zip** `onnxruntime-win-x64-1.32.0.zip` → `lib\` | URL + SHA-256 pinned in `build_tools/MANIFEST.md` (`aaa1d04f…d127`) and in `windows/build-driver.ps1`; same 1.32.0 version as the Linux pin in `install-recolor.sh:23-25`. Headers are all the build needs (`FindONNXRuntime.cmake` is headers-only); the DLL is a pure runtime artifact. vcpkg's `onnxruntime` port is the alternative route (source build; supplement §6.2). |
| `vulkan-1.dll` | Vulkan loader: vcpkg's `vulkan-loader`, put into `bin\` by the install | Windows usually has one from the graphics driver as well. The copy in `bin\` comes first in the search order (below), so an old one there would shadow a newer one in Windows. Which one the service loads wasn't looked at. |
| `*.onnx` models | Mercury: downloaded by `build-driver.ps1` (SHA-pinned mirrors); MediaPipe/UmeTrack: repo's `models/` | `build-driver.sh:442-473` is the Linux counterpart of the same deployment. |

## PATH / DLL search notes (why side-by-side matters)

1. **Application-directory-first:** `LoadLibrary`/`LoadLibraryEx` with a bare name
   searches the *exe's own directory* first (standard Windows DLL search order —
   [Microsoft: DLL Search Order](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order)).
   That is why `onnxruntime.dll` belongs next to `monado-service.exe`: the loader's
   Windows branch tries the plain name `"onnxruntime.dll"` first, then falls back to
   `XRT_ONNXRUNTIME_LIBDIR` (the folder CMake found the import lib in —
   `onnx_wrapper.cpp` Windows branch, T3's seam). Side-by-side ⇒ the first path
   always works, even if `%PATH%` is wrong.
2. **The manifest's `library_path` is relative** (`bin\\openxr_monado.dll`, from the
   manifest's own folder), so `openxr_monado.json` stays in the install folder and
   `openxr_monado.dll` in its `bin\`. Moving one without the other breaks app-side
   loading. (Manifest `library_path` semantics:
   [Khronos loader spec](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#runtime-manifest-file-format).)
3. **vcpkg app-local deployment:** with `-DX_VCPKG_APPLOCAL_DEPS_INSTALL=ON` (what
   `build-driver.ps1` passes in vcpkg mode, and what upstream CI uses — supplement
   §6.2), vcpkg's runtime DLLs are deployed next to the exes. **Not
   `onnxruntime.dll`:** it is loaded at run time and nothing links to it, so
   `build-driver.ps1 -Install` copies it into `bin\`. Programs started from the build
   tree need their own copy beside them: Windows 11 has an older `onnxruntime.dll`
   (1.17 on the PC this was found on) in System32, which loads without an error.
4. **`vulkan-1.dll`:** the Vulkan loader is found via the system DLL search (its own
   folder or `%PATH%`); putting a copy next to the exe works (app-dir-first again) but
   see the stale-loader caveat above. The service's Vulkan usage is
   device-enumeration + compositing (`comp_main` is Vulkan-only on all platforms;
   app-side D3D is client-side).
5. **Service vs client:** `monado-service.exe` runs out-of-process; OpenXR apps load
   `openxr_monado.dll` (a thin IPC client — named pipes) and talk to the service. The
   app does **not** need `onnxruntime.dll`/`vulkan-1.dll` next to *it*; the service
   needs them next to *it*.
6. **No admin, no registration:** running the layout above needs no elevation — the
   one-time elevated step is the WinUSB bind only (`winusb-binding.md`). Seen on
   2026-12-24: the service starts with no headset attached, logs the prober scan and
   exits cleanly; a client connects with `XR_RUNTIME_JSON` pointing at the manifest.

## State, 2026-12-24

- [x] `build-driver.ps1 -Install` fills the layout, ONNX Runtime included (not with `-SkipOrt`).
- [x] The hand tracking models: `build-driver.ps1` puts them in place at the end of a build, except
      with `-SkipModels`.
- [x] The service runs from it, without a headset and with one (`hardware-session.md`).
- [x] The SteamVR plugin has its own folder with its own copies of the DLLs (`steamvr-plugin.md`).
- [ ] Which `vulkan-1.dll` is used, and whether to ship one.
- [ ] The replay harnesses (`ctreplay`, `driver_ht_replay`) on Windows.

## Sources

- `monado/cmake/MonadoOpenXRRuntime.cmake:145-170` (Windows install: manifest at the top, target + `$<TARGET_RUNTIME_DLLS>` into BINDIR; the RUNTIME_DEPENDENCY_SETS comment).
- `monado/src/xrt/auxiliary/util/u_file.c` (Windows model-dir branch, `%LOCALAPPDATA%`); commit `b89a154` (T3 seams: onnx loader + model dir).
- `build_tools/MANIFEST.md` (ORT win zip URL/SHA; prefix layout; Vulkan loader in `prefix/bin`).
- `install-recolor.sh:23-25` (the SHA-pin convention this follows; Linux 1.32.0 pin).
- [Khronos loader spec — manifest format](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#runtime-manifest-file-format) (`library_path` semantics).
- [Microsoft — Dynamic-Link-Library Search Order](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order) (app-dir-first).
- [Monado winbuild.html](https://monado.pages.freedesktop.org/monado/winbuild.html) (Vulkan SDK dependency; service model).
- Supplement §6.2 (vcpkg app-local deps; ORT routes), plan §I Phase 3/7/9/10.
