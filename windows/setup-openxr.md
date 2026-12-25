# OpenXR runtime activation on Windows

How an OpenXR application finds Monado as its runtime on Windows. Two routes:

1. **`XR_RUNTIME_JSON` environment variable** — recommended for testing (no admin,
   no registry, per-shell).
2. **Registry** — the spec-defined "installed runtime" route (HKLM; needs elevation
   to write).

The Monado Windows build **installs the manifest JSON but deliberately writes no
registry keys** (`monado/CMakeLists.txt:43-49` — the `XRT_OPENXR_INSTALL_ACTIVE_RUNTIME`
option sits inside `if(NOT WIN32 AND NOT ANDROID)`; the Windows branch of
`monado/cmake/MonadoOpenXRRuntime.cmake:145-190` installs `openxr_monado.json` into
the install folder itself, with the relative `library_path` `bin\\openxr_monado.dll`). Activation is therefore the user's
job — which is exactly what this doc and `openxr-runtime-activate.reg` are for
(plan §C Class C item 2; plan §I Phase 3/9).

> **What the manifest is:** the build produces `openxr_monado-dev.json` (build tree)
> or `openxr_monado.json` (install tree) — a JSON file whose `runtime.library_path`
> points at `openxr_monado.dll` (relative → resolved relative to the manifest's own
> directory; a bare filename → the system DLL search path). Manifest format:
> [Khronos loader spec, Runtime Manifest File Format](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#runtime-manifest-file-format).

## Route 1 — `XR_RUNTIME_JSON` (recommended for testing)

The loader checks this variable first; **if it is set, the standard registry location
is not consulted at all** ([Khronos loader spec, Overriding the Default Runtime
Usage](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#overriding-the-default-runtime-usage)).
Monado's own Windows build doc calls this "the easiest way to test"
([winbuild.html → Run hello_xr](https://monado.pages.freedesktop.org/monado/winbuild.html#run-hello-xr)).

**cmd.exe:**

```bat
set XR_RUNTIME_JSON=C:\path\to\monado\build\openxr_monado-dev.json
monado-service.exe        (service build: start the service first)
your_openxr_app.exe
```

**PowerShell:**

```powershell
$env:XR_RUNTIME_JSON = "C:\path\to\monado\build\openxr_monado-dev.json"
.\monado-service.exe
.\your_openxr_app.exe
```

Notes:

- The variable is **per-process/per-shell**: set it in the same shell that launches
  both the service and the client. For a persistent per-user setting,
  `setx XR_RUNTIME_JSON "<path>"` (takes effect in *new* shells).
- Use the **dev manifest in the build tree** for run-from-build-tree testing; the
  install-tree manifest (`openxr_monado.json`) after `cmake --build ... --target install`.
- This is the route plan §I Phase 3's completion test uses ("an OpenXR client
  connects via IPC" — named pipes on Windows; no registry state to clean up).

## Route 2 — registry (the "installed runtime" route)

Spec-defined location ([Khronos loader spec, Windows Active Runtime
Location](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#windows-active-runtime-location)):

| | |
|---|---|
| Key | `HKEY_LOCAL_MACHINE\SOFTWARE\Khronos\OpenXR\1` |
| Value | `ActiveRuntime` (REG_SZ) |
| Value data | **full path** to the runtime's manifest JSON, e.g. `C:\psvr2-driverkit\install-win\openxr_monado.json` |

- **32-bit clients on 64-bit Windows** read a redirected view — the spec's note gives
  `HKEY_LOCAL_MACHINE\WOW6432Node\SOFTWARE\Khronos\OpenXR\1` for those
  ([same spec section](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#windows-active-runtime-location)).
  Monado itself is 64-bit; if a 32-bit test client must see the runtime, write the
  same value under the WOW6432Node path too. **EXPERIMENT:** which view your test
  clients actually read — record it.
- **HKCU is not a route.** The spec defines only HKLM, and the official loader does
  not consult `HKEY_CURRENT_USER\SOFTWARE\Khronos\OpenXR\1` (Vrex OpenXR
  troubleshooting: "HKEY_CURRENT_USER — do not rely on it … not consulted by the
  loader", <https://academy.vrex.no/knowledge-base/openxr-deep-troubleshooting>).
  The per-user equivalent of "activation without admin" is Route 1's environment
  variable (or `setx`), not HKCU. *(The task brief mentioned an HKLM/HKCU pair; this
  is the corrected, source-checked version — see task-9-report.md.)*
- **AvailableRuntimes enumeration** (optional, for runtime pickers): each installed
  runtime may add a DWORD under
  `HKLM\SOFTWARE\Khronos\OpenXR\1\AvailableRuntimes` whose *name* is the manifest's
  full path and whose data is `0` (discoverable) / non-zero (hidden)
  ([spec, Windows Installed Runtimes Enumeration](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc#windows-installed-runtimes-enumeration)).
  Monado's build doesn't write these either; skip unless a picker tool needs them.

### First, note the present value

Writing the key replaces the runtime that is active now, and Windows keeps no copy of
the old value. Read it and write it down first (this only reads):

```bat
reg query "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime
```

With SteamVR as the active runtime it shows, for example:

```text
ActiveRuntime    REG_SZ    C:\Program Files (x86)\Steam\steamapps\common\SteamVR\steamxr_win64.json
```

If it says that the key or value cannot be found, there is none: note that too. To
start one program with Monado, use Route 1 instead; it leaves this value alone.

### Writing it

**Option A — the provided `.reg` snippet** (`openxr-runtime-activate.reg` in this
folder): edit the one path inside it, then right-click → Merge (elevated). Its first
line, `Windows Registry Editor Version 5.00`, has to stay the first line: with comments
in front of it, Windows refuses the file. **Not tried:** this file has not been
imported.

**Option B — `reg add` by hand (elevated command prompt; not tried):**

```bat
reg add "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime /t REG_SZ /d "C:\psvr2-driverkit\install-win\openxr_monado.json" /f
```

### Undoing it

Put back **exactly the value you noted**, from an elevated command prompt. With
SteamVR's as the example (not tried):

```bat
reg add "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime /t REG_SZ /d "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\steamxr_win64.json" /f
```

**Only if there was no value before**, delete it instead (not tried):

```bat
reg delete "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime /f
```

Deleting does not bring the earlier runtime back: it leaves the PC with no active
OpenXR runtime.

Afterwards run the `reg query` from above again and compare with what you noted.

If you also wrote the value for 32-bit programs
(`HKLM\SOFTWARE\WOW6432Node\Khronos\OpenXR\1`), note and put back that one separately.
It is not the same: SteamVR's ends in `steamxr_win32.json` there.

### Verifying

- Any OpenXR client launched *without* `XR_RUNTIME_JSON` should now talk to Monado:
  `monado-service.exe` logs a session create; the client's `xrEnumerateInstanceProperties`
  reports Monado's runtime name.
- Cross-check the registry with `reg query "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime`.
- **EXPERIMENT (Phase 9):** a third-party OpenXR title runs with full tracking —
  head pose, controller poses, hand joints, gaze, passthrough
  (`-DXRT_FEATURE_OPENXR_LAYER_FB_PASSTHROUGH=ON` at configure; default OFF,
  `monado/CMakeLists.txt:475`).

## Interaction with other runtimes

SteamVR's runtime registers itself the same way (its own `ActiveRuntime` value).
Writing the Monado value **replaces** whatever was active before — that is the point
of the key; to undo it, put the noted value back as above. If SteamVR re-activates itself on launch
(it does, on some versions), re-apply or use Route 1 for Monado testing and leave the
system default alone. *(Community-standard practice; mark EXPERIMENT for this
specific machine.)*

## Sources

- [Khronos OpenXR loader spec — runtime.adoc](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/specification/loader/runtime.adoc) (fetched 2026-12-23): Windows active-runtime key, WOW6432Node note, AvailableRuntimes, `XR_RUNTIME_JSON` override semantics, manifest format.
- [Monado winbuild.html](https://monado.pages.freedesktop.org/monado/winbuild.html) (fetched 2026-12-23): `XR_RUNTIME_JSON` as the easiest test route; "proper install … involves registry modifications"; vcpkg/toolchain guidance.
- Repo: `monado/CMakeLists.txt:43-49` (active-runtime install option is non-Windows), `monado/cmake/MonadoOpenXRRuntime.cmake:145-190` (Windows manifest install, no registry writes), plan §C Class C item 2, §I Phase 3/9.
- [Vrex OpenXR deep troubleshooting](https://academy.vrex.no/knowledge-base/openxr-deep-troubleshooting) — HKCU not consulted by the loader.
