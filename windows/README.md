# windows/ — Windows provisioning & packaging kit

**This folder is tooling for the user's future Windows machine. Nothing here is built,
installed, or referenced by any CMake target on any platform — the Linux build and the
Windows build are untouched until a human runs these scripts/docs on purpose.**
(Plan §H: new top-level `windows/` tooling is referenced by no CMake target on any
platform; the only `windows/` hits in CMakeLists.txt files are comment-only doc
pointers to `windows/deploy-layout.md`, added by the steamvr_psvr2 win64 branch —
no build logic reads this directory.)

It exists because `build-driver.sh` / `install-deps.sh` / `udev/` are Linux-bound
(bash + package managers + udev), and the Windows side needs its own provisioning:
driver binding, build orchestration, runtime activation, and deployment layout
(plan §C Class C items 1–3; supplement §6.3).

## Contents

| File | What it is | Run/import it when |
|---|---|---|
| `winusb-binding.md` | How to get the PSVR2 headset (`054c:0cde`) onto WinUSB: Sony's package (Route A, recommended) or Zadig/draft INF (Route B) | Phase 4/5 hardware experiment, before first headset open |
| `psvr2-winusb.inf` | **DRAFT** WinUSB INF for the 7 interfaces the driver claims | Only if Route B is chosen; read `winusb-binding.md` first |
| `build-driver.ps1` | Windows build orchestration (VS2022 dev shell + vcpkg-or-prefix + the supplement §6.3 flags + ORT/models deployment) | Any Windows build of the driver (Phases 1–3) |
| `app-scripts.md`, `launch-steamvr.ps1`, `launch-openxr.ps1` and the others it lists | Windows versions of the scripts the DriverKit app uses, and what each setting does on Windows; `tests/test-app-scripts.ps1` tests them | Started by the app, or from PowerShell |
| `setup-openxr.md` | OpenXR runtime activation: `XR_RUNTIME_JSON` env var (recommended for testing) and the registry route | Phase 3/9, first client connection |
| `openxr-runtime-activate.reg` | Registry-import snippet for the HKLM active-runtime key (**reversible**, see the file's comments) | Only after `setup-openxr.md`'s caveats |
| `controller-pairing.md` | Pairing the Sense controllers in Windows Settings, connected versus only paired, troubleshooting | Phase 6, before the controllers are used |
| `hardware-session.md` | The hardware session D1-D4 in plain words: what you do, how long it takes, what is written to the devices, how to stop | Before the session |
| `hardware-session.ps1` | Runs that session, one stage per step, and judges each plan criterion from the logs and recordings | Phases 4-7, with the devices |
| `headset-display.md` | **Proposal, not applied:** letting Windows see the PS VR2's display on an NVIDIA card, for a picture from `monado-service` without SteamVR; the exact change, its price, how to undo it, AMD and Intel | Before `headset-display.ps1` |
| `headset-display.ps1` | Shows, sets and takes back that change (`status`, `show`, `apply`, `undo`) | `status` and `show` any time, they change nothing; `apply` only after reading `headset-display.md` |
| `tests/headset-display.tests.ps1` | Tests of that script on a stand-in registry key; needs no headset, touches no real entry | After changing the script |
| `deploy-layout.md` | The win64 output layout: which DLLs sit next to `monado-service.exe` and where each comes from | Packaging / running the service |
| `steamvr-plugin.md` | The SteamVR plugin: what is off on Windows and why, its settings, files and tests | Building or testing the plugin (Phase 10) |
| `package.ps1` | Makes the package for users from an install folder of `build-driver.ps1`: driver, DriverKit app, models, scripts, licences, `package.json` with SHA-256 hashes, zip. Uploads nothing | A build is to be given to someone |
| `driverkit-app.md` | The DriverKit app on Windows: its functions and settings, what it expects from the scripts, the Driver tab and package, open decisions | Working on the app, its scripts or packaging |

## Framing: "run on Windows later"

- None of these files have been executed: there is no Windows machine in this
  workspace. Verification here is file review + source citation only (plan §C:
  "No live testing available").
- Every factual claim about Windows behavior cites a source (URL or repo
  `file:line`); anything unverified is marked **EXPERIMENT** — the same labeling
  discipline as the plan's open questions and the supplement's evidence ledger.
- The hardware-experiment checklists these files feed are plan §I **Phase 4/5**
  (WinUSB bind + headset streams) and **Phase 6** (Sense controllers over HOGP):
  `reports/PSVR2 DriverKit Windows Port.md` §I.

## Linux-neutrality proof

This directory contains no binaries, no CMake, and nothing any build system reads.
`grep -rn "windows/" --include=CMakeLists.txt` over the repository matches only
comment-only doc pointers (to `windows/deploy-layout.md`) added by the steamvr_psvr2
win64 branch — no CMake target, include, or import reads anything under `windows/`
(the original "no matches" claim in `task-9-report.md` predates those comments).
