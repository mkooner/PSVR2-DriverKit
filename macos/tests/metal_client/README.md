# WP-16: the Metal sign-in test

What it is: a small app that asks the runtime for Metal and checks the answers. It is the
test for WP-16 (XR_KHR_metal_enable): the extension is listed, the requirements call
returns this Mac's GPU, and the three wrong-queue cases give the errors the OpenXR
specification names. No pictures are drawn — that is WP-17 — and nothing here touches USB
or the display.

## Run it

```sh
macos/tests/metal_client/run-tests.sh            # needs build-macos-metal with -DXRT_MACOS_METAL_HANDLES=ON
macos/tests/metal_client/run-tests.sh /path/to/build-dir
```

Exit code: 0 all checks passed, 1 a check failed, 2 it couldn't be built or run. The
runtime's own log (including the error messages the runtime logged) is in `build/run.log`
beside this file and is printed by the script.

## The checks

| # | What the app does | What must happen |
|---|---|---|
| 1 | create an instance with `XR_KHR_metal_enable` enabled; list the extensions | the list contains `XR_KHR_metal_enable` |
| 2 | call `xrGetMetalGraphicsRequirementsKHR` | `XR_SUCCESS`; `metalDevice` is the same device object `MTLCreateSystemDefaultDevice` returns (this Mac's GPU) |
| 3 | `xrCreateSession` with the binding's `commandQueue` NULL, after the requirements call | `XR_ERROR_GRAPHICS_DEVICE_INVALID` |
| 4 | `xrCreateSession` with a queue whose device is another object, after the requirements call | `XR_ERROR_GRAPHICS_DEVICE_INVALID` |
| 5 | `xrCreateSession` with a real queue, **without** the requirements call | `XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING` |
| 6 | `xrCreateSession` with everything right | `XR_ERROR_INITIALIZATION_FAILED` — WP-16's provider is a stub, so the session fails with a clear message instead of drawing. WP-17 turns this case into a session that works |
| 7 | `xrCreateSession` with the binding, but the extension was not enabled at instance creation | `XR_ERROR_FUNCTION_UNSUPPORTED` — the answer this runtime gives for every graphics binding whose extension is not enabled (Vulkan and D3D included) |

Each case gets a fresh instance and system, because "requirements asked for?" and the
cached device live in the system.

## The stand-in for "another GPU"

This Mac has exactly one Metal device, so a real queue on a second GPU cannot be made.
Check 4 uses `MetalClientFakeQueue`, an object whose `-device` answer is a different,
stable, non-Metal object. The runtime's check is a pointer comparison against the device
the requirements call returned, so this proves the check fires for "not the device the
requirements named". A real two-GPU Mac does not exist on Apple Silicon, so there is
nothing further to confirm on hardware for this case.

## How the runtime is loaded

The same way `macos/tests/fake_headset/fake_app.c` does it: `dlopen` the runtime dylib
and negotiate the loader interface, so no OpenXR manifest and no loader are needed. The
run uses `XRT_COMPOSITOR_NULL=1`, the headless environment the fake headset's `fake_app`
uses: no window and no Vulkan device, while every check below still runs (the checks live
in the OpenXR layer; the session's native compositor is created over the null one). The
headset is the simulated one — the default when no PS VR2 is on USB — and no USB device
is opened by the test itself.

## Evidence level

Simulated. The checks run against the runtime built from this tree with
`-DXRT_MACOS_METAL_HANDLES=ON`; nothing here says anything about a headset.