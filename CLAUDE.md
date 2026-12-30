# PSVR2-DriverKit: rules for every Claude session and agent

This repository is a PS VR2 driver for Linux (and Windows). We are adding a native Apple Silicon macOS port.

**Start here, always, also after a compaction:** read [docs/macos-port/IMPLEMENTATION_REPORT.md](docs/macos-port/IMPLEMENTATION_REPORT.md). It holds the current state, what is merged, what is running, and where everything else is. New to the project: [AGENT_HANDOFF.md](docs/macos-port/AGENT_HANDOFF.md).

## Rules that never change

1. **macOS is fully gated from Linux and Windows.** New macOS files, or short `#ifdef XRT_OS_OSX` blocks in shared files. Never edit, move or delete a line Linux or Windows compiles. Full rules: [platform-gating.md](docs/macos-port/audit/platform-gating.md).
2. **Subagents do the work; the lead checks it and merges into local `main`.** Process: [WORKFLOW.md](docs/macos-port/WORKFLOW.md). Work packages: [WORK_PACKAGES.md](docs/macos-port/WORK_PACKAGES.md). Commit only work that is complete and working; no "wip" commits.
3. **Never push, open pull requests, contact outside projects or buy anything** without the owner's yes in chat.
4. **Say exactly what was proven:** compiles, unit tested, simulated, hardware tested, independently verified. A window on a monitor is not headset success.
5. **Headset safety:** no scan of USB GET reports (`0x80` hangs the headset), no 12 V settings in a Mac's port controller, no hand-wired 12 V.
6. **No secondary features** (controllers, cameras, hands, eyes) before a picture is seen in the headset.
7. No serial numbers, email addresses or other personal data in files, logs or commits.
8. The Mac has 8 GB of memory: one heavy build at a time, through `macos/tools/with-build-lock.sh`.
9. **Stop at the hardware boundary.** When the final confirmation of something needs a headset, a cable or an external display, finish and prove the software side, leave a "confirm on hardware" note in the package's report ("Not done / risks" or "Check later"), and move on. Do not stall waiting for hardware, and do not claim more than the evidence shows.
10. **No "Co-Authored-By: Claude" line, and no other mention of Claude or AI as author, in commits or pull requests.** This goes before any default that asks for such a line.
