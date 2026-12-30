// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The window without a screen, clicked and typed into, with stand-ins for the scripts.

use super::grey::{self, CONTROLS, SETTINGS};
use super::launcher::{status_call, Job, News};
use super::store::{self, tests::folder};
use super::{checks, scripts};
use crate::{app_settings, load_config, Launcher, Tab};
use eframe::egui::{self, Event, Modifiers, PointerButton, Pos2, Rect};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::time::Duration;
use std::{fs, thread};

struct Try {
    ctx: egui::Context,
    l: Launcher,
    texts: Vec<(String, Rect)>,
    width: f32,
    /// Every line of the texts, where its letters are.
    lines: Vec<(String, Rect)>,
    height: f32,
    /// For picture(): what the last frame drew, and the textures so far.
    shapes: Vec<egui::epaint::ClippedShape>,
    textures: BTreeMap<egui::TextureId, egui::ColorImage>,
}

impl Try {
    /// The screens as the window gets them, from the stand-in for the tool that lists them.
    fn screens(&mut self) {
        let s = scripts::screens(self.l.mac.root.as_ref().unwrap());
        self.l.mac.to.send(News::Screens(s)).unwrap();
        self.frames(vec![]);
    }

    fn wait_for(&mut self, text: &str) {
        for _ in 0..600 {
            self.frame(vec![]);
            if self.sees(text) {
                return self.frames(vec![]);
            }
            thread::sleep(Duration::from_millis(50));
        }
        panic!("no {text:?} in {:?}", self.texts);
    }

    fn new(root: &Path, home: &Path) -> Self {
        store::TEST_FOLDER.set(Some(home.into()));
        let ctx = egui::Context::default();
        crate::theme::install(&ctx);
        let mut l = Launcher::new(crate::background::Wake::default());
        l.mac.root = Some(root.into());
        l.first_look(&ctx);
        let mut t = Try { ctx, l, texts: vec![], width: 980.0, lines: vec![], height: 5000.0, shapes: vec![], textures: BTreeMap::new() };
        t.frames(vec![]);
        t
    }

    fn input(&mut self, input: egui::RawInput) {
        let input = egui::RawInput { screen_rect: Some(Rect::from_min_size(Pos2::ZERO, egui::vec2(self.width, self.height))), focused: true, ..input };
        let l = &mut self.l;
        let out = self.ctx.run_ui(input, |ui| {
            l.draw(ui);
            l.app_settings_ui(&ui.ctx().clone());
            l.real_prompt(&ui.ctx().clone());
        });
        for (id, d) in out.textures_delta.set {
            let egui::ImageData::Color(new) = d.image;
            match d.pos {
                None => drop(self.textures.insert(id, (*new).clone())),
                Some([x, y]) => {
                    let old = self.textures.get_mut(&id).unwrap();
                    for (i, row) in new.pixels.chunks(new.size[0]).enumerate() {
                        let at = (y + i) * old.size[0] + x;
                        old.pixels[at..at + row.len()].copy_from_slice(row);
                    }
                }
            }
        }
        self.shapes = out.shapes.clone();
        self.texts.clear();
        self.lines.clear();
        for s in out.shapes {
            if let egui::Shape::Text(t) = s.shape {
                for row in &t.galley.rows {
                    let from_to = row.glyphs.iter().filter(|g| !g.chr.is_whitespace()).fold(None, |r: Option<(f32, f32)>, g| Some((r.map_or(g.pos.x, |r| r.0), g.pos.x + g.advance_width)));
                    if let Some((from, to)) = from_to {
                        let at = t.pos + row.pos.to_vec2();
                        self.lines.push((row.text(), Rect::from_min_max(at + egui::vec2(from, 0.0), at + egui::vec2(to, row.size.y))));
                    }
                }
                self.texts.push((t.galley.text().into(), t.visual_bounding_rect()));
            }
        }
    }

    /// The last frame as a PNG file, drawn without a screen: two pixels to a point.
    fn picture(&mut self, file: &Path) {
        const PPP: f32 = 2.0;
        let (w, h) = ((self.width * PPP) as usize, (self.height * PPP) as usize);
        let mut out = vec![[0.0_f32; 4]; w * h];
        for p in self.ctx.tessellate(self.shapes.clone(), self.ctx.pixels_per_point()) {
            let egui::epaint::Primitive::Mesh(mesh) = p.primitive else { continue };
            let Some(tex) = self.textures.get(&mesh.texture_id) else { continue };
            let sample = |uv: Pos2| {
                let at = |v: f32, n: usize| (v * n as f32 - 0.5).clamp(0.0, n as f32 - 1.0);
                let (x, y) = (at(uv.x, tex.size[0]), at(uv.y, tex.size[1]));
                let px = |x: usize, y: usize| tex.pixels[y.min(tex.size[1] - 1) * tex.size[0] + x.min(tex.size[0] - 1)].to_array().map(f32::from);
                let (i, j, fx, fy) = (x as usize, y as usize, x.fract(), y.fract());
                let (a, b, c, d) = (px(i, j), px(i + 1, j), px(i, j + 1), px(i + 1, j + 1));
                std::array::from_fn::<f32, 4, _>(|k| (a[k] * (1.0 - fx) + b[k] * fx) * (1.0 - fy) + (c[k] * (1.0 - fx) + d[k] * fx) * fy)
            };
            for t in mesh.indices.chunks(3) {
                let v = [t[0], t[1], t[2]].map(|i| mesh.vertices[i as usize]);
                let q = v.map(|v| v.pos * PPP);
                let side = |a: Pos2, b: Pos2, c: Pos2| (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
                let area = side(q[0], q[1], q[2]);
                let bounds = Rect::from_points(&q).intersect(Rect::from_min_max(p.clip_rect.min * PPP, p.clip_rect.max * PPP));
                if area == 0.0 || !bounds.is_positive() {
                    continue;
                }
                for y in bounds.top().max(0.0) as usize..(bounds.bottom().ceil() as usize).min(h) {
                    for x in bounds.left().max(0.0) as usize..(bounds.right().ceil() as usize).min(w) {
                        let c = egui::pos2(x as f32 + 0.5, y as f32 + 0.5);
                        let f = [side(q[1], q[2], c) / area, side(q[2], q[0], c) / area, side(q[0], q[1], c) / area];
                        // The upper of two triangles' common edge isn't drawn twice in a way that shows.
                        if f.iter().any(|f| *f < 0.0) || !bounds.contains(c) {
                            continue;
                        }
                        let mix = |g: &dyn Fn(&egui::epaint::Vertex) -> f32| (0..3).map(|k| f[k] * g(&v[k])).sum::<f32>();
                        let texel = sample(egui::pos2(mix(&|v| v.uv.x), mix(&|v| v.uv.y)));
                        let color: [f32; 4] = std::array::from_fn(|k| mix(&|v| f32::from(v.color.to_array()[k])) * texel[k] / 255.0);
                        let under = &mut out[y * w + x];
                        for k in 0..4 {
                            under[k] = color[k] + under[k] * (1.0 - color[3] / 255.0);
                        }
                    }
                }
            }
        }
        let mut png = png::Encoder::new(fs::File::create(file).unwrap(), w as u32, h as u32);
        png.set_color(png::ColorType::Rgb);
        png.set_depth(png::BitDepth::Eight);
        let bytes: Vec<u8> = out.iter().flat_map(|p| [p[0], p[1], p[2]].map(|v| v.round().clamp(0.0, 255.0) as u8)).collect();
        png.write_header().unwrap().write_image_data(&bytes).unwrap();
    }

    fn frame(&mut self, events: Vec<Event>) {
        self.input(egui::RawInput { events, ..Default::default() });
    }

    /// Until everything has found its place: a table needs a few pictures for that.
    fn frames(&mut self, events: Vec<Event>) {
        self.frame(events);
        self.frame(vec![]);
        for _ in 0..12 {
            let before = self.texts.clone();
            self.frame(vec![]);
            if self.texts == before {
                return;
            }
        }
    }

    fn drop_file(&mut self, path: PathBuf) {
        self.l.dropped.push(path);
        self.frames(vec![]);
    }

    fn sees(&self, text: &str) -> bool {
        self.texts.iter().any(|t| t.0.contains(text))
    }

    fn click_at(&mut self, pos: Pos2) {
        let button = |pressed| Event::PointerButton { pos, button: PointerButton::Primary, pressed, modifiers: Modifiers::NONE };
        self.frame(vec![Event::PointerMoved(pos)]);
        self.frame(vec![button(true)]);
        self.frames(vec![button(false)]);
    }

    /// Clicks on the last text that is exactly this one.
    fn click(&mut self, text: &str) {
        let pos = self.texts.iter().rev().find(|t| t.0 == text).unwrap_or_else(|| panic!("no {text:?} in {:?}", self.texts)).1.center();
        self.click_at(pos);
    }

    fn write(&mut self, field: &str, text: &str) {
        self.click(field);
        self.frames(vec![Event::Text(text.into())]);
    }

    fn status(&mut self) {
        let (code, text) = status_call(self.l.mac.root.clone().unwrap(), &self.l.cfg).run();
        self.l.mac.to.send(News::Status(scripts::read_status(code, &text))).unwrap();
        self.frames(vec![]);
    }

    /// As the watching thread does after a job: ask macos/service.sh again.
    fn service_status(&mut self) {
        let (code, text) = scripts::service_call(self.l.mac.root.clone().unwrap(), &["status"]).run();
        self.l.mac.to.send(News::Service(scripts::read_service_status(code, &text))).unwrap();
        self.frames(vec![]);
    }

    fn finish(&mut self) {
        for _ in 0..600 {
            self.frame(vec![]);
            if self.l.mac.job.is_none() {
                self.frames(vec![]);
                return self.status();
            }
            thread::sleep(Duration::from_millis(50));
        }
        panic!("still busy: {}", self.l.message);
    }

    fn conf(&self) -> String {
        fs::read_to_string(store::conf_file()).unwrap_or_default()
    }
}

/// Scripts that note how they were called, and answer like the real ones.
fn stand_ins(root: &Path) -> impl Fn() -> String + use<> {
    let app = root.join("macos/app");
    fs::create_dir_all(&app).unwrap();
    let note = "cd \"$(dirname \"$0\")\"; [ \"${0##*/}\" = status.sh ] || { printf '%s' \"${0##*/}\"; printf ' [%s]' \"$@\"; echo \" ${DRIVERKIT_BUILD_DIR:-}\"; } >>calls\n";
    for (name, text) in [
        ("status.sh", "if [ -e run ]; then r=0; echo 'Program: /x is running (process 5).'; echo 'Headset in use: the made-up one'; else r=1; echo 'Program: nothing is running.'; fi; echo \"Driver: built, in ${DRIVERKIT_BUILD_DIR:-/b d}\"; echo \"Headset: $(cat headset 2>/dev/null || echo 'not connected.')\"; exit $r"),
        ("launch.sh", "touch run; echo 'Started /x (process 5).'; echo 'Stop it with: macos/app/stop.sh'"),
        ("stop.sh", "echo 'Stopping /x...'; [ $# -gt 0 ] || { echo 'It is still running. End it by force: macos/app/stop.sh --force' >&2; exit 1; }; rm run; echo Stopped"),
        ("collect-logs.sh", "echo 'Made /r.txt'"),
    ] {
        fs::write(app.join(name), format!("{note}{text}\n")).unwrap();
    }
    move || fs::read_to_string(app.join("calls")).unwrap_or_default()
}

/// A stand-in for macos/service.sh: it notes how it was called, as the app scripts' stand-ins do, and answers like
/// the real one: `status` exits 0 only when the service "runs", and start/stop say what the real script says.
fn service_stand_in(root: &Path) {
    program(
        &root.join("macos/service.sh"),
        r#"cd "$(dirname "$0")"
[ "${1:-}" = status ] || { printf '%s' "${0##*/}"; printf ' [%s]' "$@"; echo " ${DRIVERKIT_BUILD_DIR:-}"; } >>app/calls
case ${1:-} in
status) if [ -e service-running ]; then echo "running, pid 42"; else echo "not started"; exit 1; fi ;;
start) touch service-running; echo "started, pid 42; log: $HOME/Library/Logs/PSVR2-DriverKit/monado-service.log" ;;
stop) rm -f service-running; echo "stopped" ;;
*) echo "unknown: ${1:-}" >&2; exit 64 ;;
esac"#,
    );
}

/// The service's build in a test's own folder: the program and its runtime file, as macos/service.sh looks for them.
fn service_build_stand_in(root: &Path) {
    let bin = root.join("build-macos-service/src/xrt/targets/service/monado-service");
    fs::create_dir_all(bin.parent().unwrap()).unwrap();
    fs::write(&bin, "#!/bin/bash\nexit 0\n").unwrap();
    fs::set_permissions(&bin, std::os::unix::fs::PermissionsExt::from_mode(0o755)).unwrap();
    fs::write(root.join("build-macos-service").join(scripts::MANIFEST), "{}").unwrap();
}

const APP: &str = "Path to an OpenXR app, or drop one here";
const ARGUMENTS: &str = "Kept for each app";

#[test]
fn every_button_does_its_work() {
    let d = folder("buttons");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    assert!(t.sees("PlayStation VR2 on macOS") && t.sees("Not connected") && t.sees("Stopped") && t.sees("Nothing is running."));
    // Without an app there is nothing to launch
    t.click("Launch app");
    assert_eq!(calls(), "");
    t.write(APP, "/a b/x");
    t.write(ARGUMENTS, "-g 'V 2");
    t.click("Launch app");
    assert!(calls().is_empty() && t.l.message.contains("inside a quotation mark"));
    t.click("-g 'V 2");
    t.frames(vec![Event::Key { key: egui::Key::End, physical_key: None, pressed: true, repeat: false, modifiers: Modifiers::NONE }, Event::Text("'".into())]);
    t.click("Launch app");
    t.finish();
    assert_eq!(calls(), "launch.sh [--simulated] [/a b/x] [-g] [V 2] \n");
    assert!(t.sees("Running") && t.sees("Started /x (process 5).") && !t.sees("macos/app/stop.sh"));
    assert_eq!(load_config().mac.args["/a b/x"], "-g 'V 2'");
    assert!(t.sees("XR_RUNTIME_JSON='/b d/openxr_monado-dev.json' SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1"));
    t.click("Launch app"); // off while it runs
    assert!(!t.sees("End by force"));
    t.click("Stop app");
    t.finish();
    assert!(t.sees("It is still running."));
    t.click("End by force");
    t.finish();
    assert!(t.sees("Stopped") && !t.sees("End by force"));
    assert_eq!(calls().lines().skip(1).collect::<Vec<_>>(), ["stop.sh [] ", "stop.sh [--force] [--wait] [2] "]);

    // The settings: each one, and back
    t.click("90 Hz");
    t.click("120 Hz");
    assert_eq!(t.conf(), "PSVR2_REFRESH_HZ=119.88\n");
    t.click("Settings");
    t.click("Flat screen");
    assert!(t.conf().contains("XRT_MACOS_FLAT=1") && t.sees("XRT_MACOS_FLAT=1"));
    t.click("Normal"); // the last one: the headset's log
    t.click("Warnings");
    assert_eq!(t.conf(), "PSVR2_REFRESH_HZ=119.88\nXRT_MACOS_FLAT=1\nPSVR2_LOG=warn\n");
    t.click("Restore defaults");
    assert_eq!(t.conf(), "");
    t.click("Collect logs for a report");
    t.finish();
    assert!(t.sees("Made /r.txt"));

    t.click("Driver"); // the tab
    assert!(t.l.tab == Tab::Compile && t.sees("The driver is complete") && t.sees("In use: /b d"));
    t.write("Empty: the one that came with DriverKit", "/my driver");
    t.click("What macOS needs"); // out of the field
    t.status();
    assert!(t.sees("In use: /my driver") && load_config().install_dir == "/my driver");
    t.click("Launcher");
    t.click("Launch app");
    t.finish();
    assert!(calls().lines().last().unwrap().ends_with(" /my driver"));
    t.click("Driver");
    t.click("Default");
    t.status();
    assert!(t.sees("In use: /b d") && load_config().install_dir.is_empty());
    fs::remove_dir_all(d).unwrap();
}

/// Start, stop and the state of monado-service in the window, a launch through it, and the KI-25 note.
#[test]
fn service_start_stop_from_the_window() {
    let d = folder("service").canonicalize().unwrap();
    let calls = stand_ins(&d);
    service_stand_in(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    // Without the service's build: greyed with the reason and the build command, and clicking does nothing.
    assert!(t.sees("Start Monado OpenXR") && t.sees("Stop Monado OpenXR") && t.sees("Stopped"));
    assert!(t.sees("The service isn't built yet") && t.sees("with-build-lock.sh") && t.sees("-DXRT_FEATURE_SERVICE=ON"));
    t.click("Start Monado OpenXR");
    t.frames(vec![]);
    assert!(t.l.mac.job.is_none() && calls().is_empty(), "{}", t.l.message);
    // Its build there: the buttons work, and the reason goes.
    service_build_stand_in(&d);
    t.frames(vec![]);
    assert!(!t.sees("The service isn't built yet"));
    // Start without a headset's screen: a window on this Mac with the simulated headset, as the tab's default is.
    t.click("Start Monado OpenXR");
    t.finish();
    t.service_status();
    assert!(t.sees("started, pid 42") && t.sees("Running") && t.sees("Open its log"), "{}", t.l.message);
    assert_eq!(calls().lines().last().unwrap(), "service.sh [start] [XRT_MACOS_WINDOWED=1] [SIMULATED_ENABLE=1] [PSVR2_REFRESH_HZ=89.91] [XRT_COMPOSITOR_SCALE_PERCENTAGE=100] [XRT_MACOS_FLAT=0] [XRT_MACOS_METAL_CPU_WAIT=1] [XRT_LOG=info] [PSVR2_LOG=info] [PSVR2_PASSTHROUGH=1] [PSVR2_SKYBOX=lake] [PSVR2_CONTROLLER_MODELS=1] [PSVR2_HAND_TRACKING=0] [PSVR2_HAND_RATE=60] [PSVR2_HAND_CAMERAS=4] [T_CONSTELLATION_HEAD_CALIB_RECALIBRATE=0] ");
    assert!(t.l.mac.service_simulated);
    // A launch goes through the service: the app gets the service's runtime.
    t.write(APP, "/usr/bin/true");
    t.click("Launch app");
    t.finish();
    let last = calls().lines().last().unwrap().to_string();
    assert!(last.starts_with("launch.sh ") && last.contains(&format!("{}/build-macos-service", d.display())), "{last}");
    // Stop, and the state goes with it.
    t.click("Stop Monado OpenXR");
    t.finish();
    t.service_status();
    assert!(t.sees("stopped") && t.sees("Stopped") && !t.sees("Open its log"));
    assert_eq!(calls().lines().last().unwrap(), "service.sh [stop] ");
    // KI-25: started with the simulated headset, and the headset's screen turns up: said, with the way back.
    t.click("Start Monado OpenXR");
    t.finish();
    t.service_status();
    t.l.mac.to.send(News::Screens(Some(vec![scripts::Screen { number: 3, about: "vendor 0x4DD9, model 1".into(), now: None, modes: vec![] }]))).unwrap();
    t.frames(vec![]);
    assert!(t.sees("The service is using the simulated headset") && t.sees("Stop the service and Start it again"));
    // A start with the headset's screen: the service draws on it, and no simulated headset is asked for.
    t.click("Stop Monado OpenXR");
    t.finish();
    t.service_status();
    t.click("Start Monado OpenXR");
    t.finish();
    assert_eq!(calls().lines().last().unwrap(), "service.sh [start] [XRT_MACOS_DISPLAY_ID=3] [PSVR2_REFRESH_HZ=89.91] [XRT_COMPOSITOR_SCALE_PERCENTAGE=100] [XRT_MACOS_FLAT=0] [XRT_MACOS_METAL_CPU_WAIT=1] [XRT_LOG=info] [PSVR2_LOG=info] [PSVR2_PASSTHROUGH=1] [PSVR2_SKYBOX=lake] [PSVR2_CONTROLLER_MODELS=1] [PSVR2_HAND_TRACKING=0] [PSVR2_HAND_RATE=60] [PSVR2_HAND_CAMERAS=4] [T_CONSTELLATION_HEAD_CALIB_RECALIBRATE=0] ");
    assert!(!t.l.mac.service_simulated);
    fs::remove_dir_all(d).unwrap();
}

/// WP-27: the sky's settings are monado-service's: its Start passes them, and the next start counts them. They are
/// not in macos.conf: an app started in-process has no sky.
#[test]
fn the_sky_settings_reach_the_service() {
    let d = folder("sky-settings").canonicalize().unwrap();
    let calls = stand_ins(&d);
    service_stand_in(&d);
    service_build_stand_in(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    // The defaults go with the start: passthrough on, the lake.
    t.click("Start Monado OpenXR");
    t.finish();
    t.service_status();
    let start = calls().lines().last().unwrap().to_string();
    assert!(start.contains("[PSVR2_PASSTHROUGH=1]") && start.contains("[PSVR2_SKYBOX=lake]") && start.contains("[PSVR2_CONTROLLER_MODELS=1]"), "{start}");
    // Another sky and off, in the Settings tab: the next start carries them. The sky is picked while the passthrough is
    // on, as its dropdown waits for that switch.
    t.click("Stop Monado OpenXR");
    t.finish();
    t.service_status();
    t.click("Settings");
    t.click("Still lake");
    t.frames(vec![]);
    t.click("Above the weather");
    t.frames(vec![]);
    t.click("Controller Models");
    t.frames(vec![]);
    t.click("Camera passthrough");
    t.frames(vec![]);
    assert!(!t.conf().contains("PSVR2_"), "{}", t.conf());
    t.click("Launcher");
    t.click("Start Monado OpenXR");
    t.finish();
    t.service_status();
    let start = calls().lines().last().unwrap().to_string();
    assert!(start.contains("[PSVR2_PASSTHROUGH=0]") && start.contains("[PSVR2_SKYBOX=clouds]") && start.contains("[PSVR2_CONTROLLER_MODELS=0]"), "{start}");
    fs::remove_dir_all(d).unwrap();
}

/// The real scripts in a folder of the test's own, with stand-ins for the driver, the headset and the tool for the screens.
fn real_scripts(d: &Path, modes: &str) {
    let from = Path::new(env!("CARGO_MANIFEST_DIR")).join("../macos/app");
    let app = d.join("macos/app");
    fs::create_dir_all(&app).unwrap();
    for f in fs::read_dir(from).unwrap().flatten().filter(|f| f.path().is_file()) {
        fs::copy(f.path(), app.join(f.file_name())).unwrap();
    }
    // Nothing of the user's: the settings, the logs and what runs are here too.
    let common = fs::read_to_string(app.join("common.sh")).unwrap();
    let at = d.display();
    fs::write(app.join("common.sh"), format!("{common}\nstate_dir='{at}/state'\nlog_dir='{at}/logs'\nsettings_file='{at}/macos.conf'\n")).unwrap();
    fs::write(app.join("headset.sh"), "echo 'Headset: connected and on (macOS sees it as a USB device).'\n").unwrap();
    let build = d.join("build-macos-metal");
    fs::create_dir_all(&build).unwrap();
    fs::write(build.join("runtime.dylib"), "").unwrap();
    fs::write(build.join(scripts::MANIFEST), r#"{"runtime":{"library_path":"runtime.dylib"}}"#).unwrap();
    let tool = d.join("macos/tools/displays/build/displays");
    fs::create_dir_all(tool.parent().unwrap()).unwrap();
    program(&tool, &format!(r#"d='{at}'; mode=$(cat "$d/mode")
case $1 in
list)
	echo "Display 1 (built-in), main screen"; echo "  current: 1x1 @ 60 Hz"; echo "   * 1x1 @ 60 Hz"
	echo "Display 3 (external), vendor 0x4DD9, model 1"; echo "  current: ${{mode/@/ @ }} Hz"
	for m in {modes}; do echo "     ${{m/@/ @ }} Hz"; done ;;
set) echo "$2 $3" >>"$d/set"; echo "$3" >"$d/mode" ;;
esac"#));
    fs::write(d.join("mode"), "1920x1080@60\n").unwrap();
}

fn program(path: &Path, text: &str) {
    fs::write(path, format!("#!/bin/bash\n{text}\n")).unwrap();
    fs::set_permissions(path, std::os::unix::fs::PermissionsExt::from_mode(0o755)).unwrap();
}

/// From the click on a rate to the screen, the driver and back, with the real launch.sh and stop.sh.
#[test]
fn each_refresh_rate_reaches_the_screen_and_the_driver() {
    let d = folder("rates").canonicalize().unwrap();
    let read = |f: &str| fs::read_to_string(d.join(f)).unwrap_or_default();
    let app = d.join("an app");
    program(&app, &format!("echo \"$PSVR2_REFRESH_HZ $PSVR2_MACOS_PANEL_SIZE $XRT_MACOS_FLAT\" >'{}/got'\necho '  head: PS VR2 HMD (X), view count: 2'\nread -r -n 1 _", d.display()));
    for (name, hz, other) in [("90 Hz", "89.91", "119.88"), ("120 Hz", "119.88", "89.91")] {
        real_scripts(&d, &format!("1920x1080@60 4000x2040@{hz}"));
        for f in ["got", "set", "macos.conf"] {
            let _ = fs::remove_file(d.join(f));
        }
        let mut t = Try::new(&d, &d);
        t.l.app_path = app.display().to_string();
        t.status();
        t.screens();
        t.frames(vec![]);
        // The connected headset is chosen by itself, and it is VR.
        assert!(t.l.mac.real && t.l.mac.screen == Some(3));
        if name == "120 Hz" {
            t.click("90 Hz");
            t.click(name);
        }
        t.click("Launch app");
        assert!(t.sees(&format!("It is set to 4000x2040 at {hz} Hz for this app. Its mode now, 1920x1080 at 60 Hz, comes back")));
        assert_eq!((read("mode").trim(), read("got").as_str()), ("1920x1080@60", ""), "nothing before the yes");
        t.click("Launch");
        t.finish();
        assert!(t.sees("Running"), "{}", t.l.message);
        assert_eq!((read("mode").trim(), read("got").trim()), (format!("4000x2040@{hz}").as_str(), format!("{hz} 4000x2040 0").as_str()));
        t.click("Stop app");
        t.finish();
        assert!(t.l.message.contains("back in its earlier mode"), "{}", t.l.message);
        assert_eq!((read("mode").trim(), read("set").trim()), ("1920x1080@60", format!("3 4000x2040@{hz}\n3 1920x1080@60").as_str()));

        // A screen that has the picture only at the other rate gets that one.
        real_scripts(&d, &format!("1920x1080@60 4000x2040@{other}"));
        fs::remove_file(d.join("got")).unwrap();
        fs::remove_file(d.join("set")).unwrap();
        t.screens();
        t.click("Launch app");
        assert!(t.sees(&format!("It is set to 4000x2040 at {other} Hz for this app.")));
        t.click("Launch");
        t.finish();
        assert_eq!((read("mode").trim(), read("got").trim()), (format!("4000x2040@{other}").as_str(), format!("{other} 4000x2040 0").as_str()));
        t.click("Stop app");
        t.finish();

        // A screen without the picture: said, no app started, nothing changed. The window says it, and so does launch.sh.
        real_scripts(&d, "1920x1080@60");
        fs::remove_file(d.join("got")).unwrap();
        fs::remove_file(d.join("set")).unwrap();
        t.screens();
        t.click("Launch app");
        assert!(!t.l.mac.ask_real && t.l.message.contains(&format!("macOS doesn't offer 4000x2040 at {hz} Hz")));
        t.l.launch_app();
        t.finish();
        assert!(t.l.message.contains(&format!("nothing was changed: macOS doesn't offer 4000x2040 at {hz} Hz")), "{}", t.l.message);
        assert_eq!((read("mode").trim(), read("got").as_str(), read("set").as_str()), ("1920x1080@60", "", ""));
    }
    fs::remove_dir_all(d).unwrap();
}

/// A stand-in for macos/headset-day.sh: it asks like the real one, and leaves the screen in another mode, as the flat steps do.
const KIT: &str = r#"echo "[$*] metal=$XRT_MACOS_METAL_CPU_WAIT runtime=$XR_RUNTIME_JSON" >>"$(dirname "$0")/../kit"
r="$(dirname "$0")/../.refs/headset-day/run-$$"; mkdir -p "$r"; echo 'step 1: OK      — found' >"$r/status.txt"
trap 'echo stopped >>"$r/../../../kit"; exit 143' TERM
echo "QUESTION: did you see the cubes in the headset? Type y or n"
read -r a; echo "What did you see? One line, or just Enter."; read -r b; echo "$a|$b" >>"$r/../../../kit"
echo 4000x2040@89.91 >"$(dirname "$0")/../mode"
[ "$a" = y ] || exit 19
echo "DONE: a picture in the headset, seen by its wearer. Report it as 'VR at 90 Hz'.""#;

#[test]
fn headset_day_from_the_window() {
    let d = folder("day").canonicalize().unwrap();
    real_scripts(&d, "1920x1080@60 4000x2040@89.91");
    assert!(std::process::Command::new("/usr/bin/git").args(["init", "-q"]).arg(&d).status().unwrap().success());
    program(&d.join("macos/headset-day.sh"), KIT);
    let kit = || fs::read_to_string(d.join("kit")).unwrap_or_default();
    let mut t = Try::new(&d, &d);
    t.status();
    t.screens();
    t.click("Headset day");
    for b in ["The Mac is charged", "nearest the hinge", "in the front port", "own power supply is on", "on your head"] {
        assert!(t.sees(b), "{b}");
    }
    // The driver is off until it is chosen, and then there is a question, every time
    t.click("With the PS VR2 driver: it sends the headset settings, and you are asked first");
    t.click("Start the run");
    assert!(t.sees("Send settings to the headset?"));
    t.click("Cancel");
    thread::sleep(Duration::from_millis(300));
    assert!(!t.l.mac.day.running() && kit().is_empty());
    t.click("At the end, the same picture once more with Metal");
    t.click("Start the run");
    t.click("Send them and start");
    // Nothing else starts meanwhile
    t.l.app_path = "/usr/bin/true".into();
    t.l.launch_app();
    assert!(t.l.mac.job.is_none() && t.l.message.contains("Not while"));
    t.wait_for("Yes, I saw them");
    t.click("Launcher");
    assert!(t.sees("Apps can be launched when it has ended"));
    t.click("Launch app");
    assert!(t.l.mac.job.is_none());
    t.click("Headset day");
    t.click("Yes, I saw them");
    t.wait_for("What did you see? In your own words");
    t.write("What you saw", "it's $(all) fine");
    t.click("Send");
    t.wait_for("You saw a picture in the headset: VR at 90 Hz.");
    let runtime = format!("metal=1 runtime={}/build-macos-metal/{}", d.display(), scripts::MANIFEST);
    assert_eq!(kit(), format!("[--graphics metal --real-driver --display-id 3] {runtime}\ny|it's $(all) fine\n"));
    assert!(t.sees("step 1: OK — found") && t.sees("Open the run's logs"));
    // It left the screen in another mode: put back on request
    assert!(t.sees("is at 4000x2040 at 89.91 Hz now. Before the run it was at 1920x1080 at 60 Hz."));
    t.click("Put the earlier mode back");
    t.finish();
    assert_eq!(fs::read_to_string(d.join("set")).unwrap(), "3 1920x1080@60\n");
    assert!(!t.sees("Put the earlier mode back"));
    // Asked again the next time. No picture, and Stop
    fs::remove_file(d.join("kit")).unwrap();
    t.click("Start the run");
    assert!(t.sees("Send settings to the headset?"));
    t.click("Cancel");
    t.click("With the PS VR2 driver: it sends the headset settings, and you are asked first");
    t.click("Start the run");
    t.wait_for("No picture");
    t.click("No picture");
    t.wait_for("What did you see? In your own words");
    t.click("Stop the run");
    t.wait_for("Stopped, as you asked.");
    assert_eq!(kit(), format!("[--graphics metal --display-id 3] {runtime}\nstopped\n"));
    // The window closes: first the run ends
    t.click("Start the run");
    t.wait_for("No picture");
    assert!(!t.l.closing(false) && !t.l.quit);
    t.wait_for("Stopped, as you asked.");
    assert!(kit().ends_with("stopped\n") && t.l.closing(false) && t.l.quit);
    // An app that was started since the window last looked: no run
    program(&d.join("an app"), "read -r -n 1 _");
    let mut other = status_call(d.clone(), &t.l.cfg);
    (other.script, other.args) = ("launch.sh", vec![d.join("an app").display().to_string()]);
    assert_eq!(other.run().0, 0);
    let before = kit();
    t.click("Start the run");
    t.wait_for("An app may still be running on the driver.");
    assert_eq!(kit(), before);
    t.status();
    assert!(t.sees("the two can't use the headset together"));
    (other.script, other.args) = ("stop.sh", vec![]);
    assert_eq!(other.run().0, 0);
    // Without the project there is nothing to run
    fs::remove_file(d.join("macos/headset-day.sh")).unwrap();
    t.status();
    assert!(t.sees("This copy of DriverKit can't do it"));
    fs::remove_dir_all(d).unwrap();
}

/// At the normal and at the smallest width no text leaves the window or lies on another.
#[test]
fn everything_fits() {
    let d = folder("fits");
    real_scripts(&d, "1920x1080@60 4000x2040@89.91");
    fs::write(d.join("macos/headset-day.sh"), "").unwrap();
    fs::create_dir(d.join(".git")).unwrap();
    let mut t = Try::new(&d, &d);
    t.status();
    t.screens();
    (t.l.mac.real, t.l.mac.screen, t.l.mac.metal) = (true, Some(3), Some(false));
    t.l.mac.tools = Some(super::tools::read(TOOLS));
    t.l.day_says(super::day::Said::Lines(format!("{}\nQUESTION: did you see the cubes in the headset?\n", "/a/long/path".repeat(40))));
    for width in [980.0, 720.0] {
        t.width = width;
        for tab in [Tab::Launcher, Tab::Settings, Tab::Day, Tab::Compile] {
            t.l.tab = tab;
            t.frames(vec![]);
            for (i, (text, at)) in t.lines.iter().enumerate() {
                assert!(at.left() >= 0.0 && at.right() <= width, "{width}: {text} at {at}");
                for (other, r) in &t.lines[i + 1..] {
                    let both = at.shrink(1.5).intersect(r.shrink(1.5));
                    assert!(both.width() <= 0.0 || both.height() <= 0.0, "{width}: {text:?} at {at} and {other:?} at {r}");
                }
            }
        }
    }
    fs::remove_dir_all(d).unwrap();
}

/// Pictures of the changed pages for a look, at the normal and the smallest window: DRIVERKIT_PICTURES=/a/folder cargo test
/// pictures -- --ignored. They are what the window draws, but drawn without a screen, so without the window's frame.
#[test]
#[ignore]
fn pictures() {
    let to = PathBuf::from(std::env::var("DRIVERKIT_PICTURES").expect("DRIVERKIT_PICTURES"));
    let d = folder("pictures").canonicalize().unwrap();
    real_scripts(&d, "1920x1080@60 4000x2040@89.91 4000x2040@119.88");
    assert!(std::process::Command::new("/usr/bin/git").args(["init", "-q"]).arg(&d).status().unwrap().success());
    program(&d.join("macos/headset-day.sh"), &format!("for n in 1 2 3 4 5 6 7 8; do echo \"step $n: a line that the run says, long enough for more than one line in the window, as most of them are, and some are longer\"; done\n{KIT}"));
    let mut t = Try::new(&d, &d);
    let ctx = t.ctx.clone();
    t.l.pictures = [
        crate::theme::texture(&ctx, "headset", include_bytes!("../../assets/headset.png")),
        crate::theme::texture(&ctx, "controller_left", include_bytes!("../../assets/controller_left.png")),
        crate::theme::texture(&ctx, "controller_right", include_bytes!("../../assets/controller_right.png")),
    ];
    t.status();
    t.screens();
    t.l.mac.metal = Some(true);
    let shoot = |t: &mut Try, name: &str| {
        for (size, w, h) in [("", 980.0, 760.0), ("-smallest", 720.0, 520.0), ("-whole", 980.0, if name == "settings" { 3600.0 } else { 1700.0 })] {
            (t.width, t.height) = (w, h);
            t.frames(vec![]);
            t.picture(&to.join(format!("{name}{size}.png")));
        }
        (t.width, t.height) = (980.0, 5000.0);
        t.frames(vec![]);
    };
    t.l.app_path = "/Applications/hello_xr".into();
    (t.l.mac.real, t.l.mac.screen) = (true, Some(3));
    shoot(&mut t, "launcher");
    t.click("Launch app");
    shoot(&mut t, "launcher-question");
    t.click("Cancel");
    t.click("Settings");
    shoot(&mut t, "settings");
    t.click("Driver");
    t.wait_for("Driver on this Mac");
    t.l.mac.tools = Some(super::tools::read(TOOLS));
    shoot(&mut t, "driver");
    t.click("Headset day");
    shoot(&mut t, "day");
    t.click("With the PS VR2 driver: it sends the headset settings, and you are asked first");
    t.click("Start the run");
    shoot(&mut t, "day-before");
    t.click("Send them and start");
    t.wait_for("Yes, I saw them");
    shoot(&mut t, "day-question");
    t.click("Yes, I saw them");
    t.wait_for("What did you see? In your own words");
    t.click("Send");
    t.wait_for("You saw a picture in the headset");
    shoot(&mut t, "day-result");
    fs::remove_dir_all(d).unwrap();
}

/// What isn't on a Mac is there, greyed out with its reason, and does nothing.
#[test]
fn greyed_out_does_nothing() {
    let d = folder("grey");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    // Something saved for them, also a value that no list has: it stays.
    for s in &mut t.l.cfg.settings {
        match (&mut s.kind, s.key.as_str()) {
            (crate::Kind::Value { value }, "PSVR2_HAND_RATE") if s.target == crate::Target::SteamVR => *value = "mine".into(),
            (_, "WAYVR" | "ASYNC") => s.enabled = true,
            _ => {}
        }
    }
    crate::save_config(&t.l.cfg).unwrap();
    t.l.cfg = crate::Config { mac: t.l.cfg.mac.clone(), ..load_config() }; // the picture's size is only in macos.conf
    t.status();
    let kept = |t: &Try| (serde_json::to_string(&t.l.cfg).unwrap(), fs::read_to_string(store::config_path()).unwrap(), t.conf(), t.l.message.clone());
    let before = kept(&t);
    assert!(before.1.matches("mine").count() == 1 && before.1 == serde_json::to_string_pretty(&t.l.cfg).unwrap());

    let labels: Vec<String> = t.l.cfg.settings.iter().filter(|s| grey::setting(s).is_some()).map(|s| s.label.clone()).collect();
    // Hand tracking and the cameras' measuring are there twice: monado-service's work, SteamVR's don't. Those by name would find both.
    let works: Vec<String> = t.l.cfg.settings.iter().filter(|s| grey::setting(s).is_none()).map(|s| s.label.clone()).collect();
    assert!(works.contains(&"Hand tracking".to_string()) && t.l.cfg.settings.iter().any(|s| s.key == "PSVR2_HAND_TRACKING" && grey::setting(s).is_some()));
    let labels: Vec<String> = labels.into_iter().filter(|l| !works.contains(l)).collect();
    let names: Vec<&str> = CONTROLS.iter().map(|c| c.2).chain(labels.iter().map(String::as_str)).chain(["2", "60 fps tracking", "4 cameras", "Left controller", "Right controller"]).collect();
    let mut found = vec![];
    for tab in [Tab::Launcher, Tab::Settings, Tab::Compile] {
        t.l.tab = tab;
        t.frames(vec![]);
        let page = t.texts.clone();
        for (text, at) in page.iter().filter(|(text, _)| names.contains(&text.as_str())) {
            found.push(text.clone());
            // On it, and on the box before it or the field after it
            for x in [at.center().x, at.left() - 12.0, at.right() + 20.0] {
                if page.iter().any(|(other, r)| other != text && r.contains(egui::pos2(x, at.center().y))) {
                    continue;
                }
                t.click_at(egui::pos2(x, at.center().y));
                t.frames(vec![Event::Text("typed".into())]);
                assert!(t.l.tab == tab && kept(&t) == before, "{text}");
                assert_eq!(t.texts.iter().map(|x| &x.0).collect::<Vec<_>>(), page.iter().map(|x| &x.0).collect::<Vec<_>>(), "{text}: nothing opened");
            }
        }
    }
    let missing: Vec<_> = names.iter().filter(|n| !found.iter().any(|f| f == *n) && !["Hand tracking rate", "Hand tracking cameras"].contains(n)).collect();
    assert!(missing.is_empty(), "{missing:?}");
    assert_eq!(calls(), "");
    assert!(t.l.mac.job.is_none() && t.l.steamvr.is_none() && t.l.service.is_none() && t.l.app.is_none());
    fs::remove_dir_all(d).unwrap();
}

/// Every reason is said on its page, none pretends to have looked, and nothing sends anyone to compile.
#[test]
fn reasons_are_said() {
    let d = folder("reasons");
    let _ = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    let mut all = String::new();
    for tab in [Tab::Launcher, Tab::Settings, Tab::Compile] {
        t.l.tab = tab;
        t.frames(vec![]);
        t.texts.iter().for_each(|x| all += &format!("{}\n", x.0.replace('\n', " ")));
    }
    for why in CONTROLS.iter().map(|c| c.3).chain(SETTINGS.iter().map(|s| s.1)) {
        assert!(all.contains(why.text()), "{why:?}");
    }
    for never in ["ompile", "Not paired", "SteamVR: not", "is registered", "Linux on macOS"] {
        assert!(!all.contains(never), "{never}");
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn the_real_headset_only_when_it_is_there_and_after_a_question() {
    let d = folder("real");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.l.app_path = "/x".into();
    t.status();
    t.click("PS VR2");
    assert!(t.sees("Nothing can be launched on it until it is connected"));
    t.click("Launch app");
    assert!(!t.l.mac.ask_real);
    fs::write(d.join("macos/app/headset"), "connected and on (macOS sees it as a USB device).").unwrap();
    t.l.mac.to.send(News::Screens(Some(scripts::read_screens("Display 3 (external), vendor 0x4DD9, model 1\nDisplay 4 (external), vendor 0x10AC, model 1\n")))).unwrap();
    t.status();
    assert!(t.sees("Connected"));
    assert_eq!(t.l.mac.screen, Some(3)); // the one that looks like it
    t.click("Launch app");
    assert!(t.l.mac.ask_real);
    t.click("Cancel");
    assert_eq!(calls(), "");
    t.click("Launch app");
    t.click("Launch"); // the question's
    t.finish();
    assert_eq!(calls(), "launch.sh [--headset] [--display-id] [3] [/x] \n");
    // Another monitor: said in the question
    fs::remove_file(d.join("macos/app/run")).unwrap();
    t.status();
    t.l.mac.screen = Some(4);
    t.click("Launch app");
    assert!(t.sees("This doesn't look like the headset."));
    // The screen went away: so does the question, and nothing starts
    t.l.mac.to.send(News::Screens(Some(vec![]))).unwrap();
    t.frames(vec![]);
    assert!(t.l.mac.screen.is_none() && !t.l.mac.ask_real && t.sees("no screen besides its main one"));
    t.l.launch_app();
    assert_eq!(calls().lines().count(), 1);
    t.l.mac.to.send(News::Screens(None)).unwrap();
    t.frames(vec![]);
    assert!(t.sees("lacks the tool that lists the screens"));
    // The next DriverKit chooses by what is connected: nothing, then the headset, and what the user picks stays.
    let mut t = Try::new(&d, &d);
    t.status();
    assert!(!t.l.mac.real);
    t.l.mac.to.send(News::Screens(Some(scripts::read_screens("Display 3 (external), vendor 0x4DD9, model 1\n")))).unwrap();
    t.frames(vec![]);
    assert!(t.l.mac.real && t.l.mac.screen == Some(3));
    t.click("Simulated");
    t.frames(vec![]);
    assert!(!t.l.mac.real);
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn answers_make_sense_in_a_window() {
    let d = folder("answers");
    let _ = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    for (job, code, text, seen) in [
        (Job::Launch, 4, "/a b/x is already running. Stop it first: macos/app/stop.sh", "/a b/x is already running. Stop it first."),
        (Job::Launch, 4, "Not started. Something may be left, but this script can't be certain.", "Not started. Something may be left, but this script can't be certain."),
        (Job::Launch, 3, "The driver isn't built yet in /b.\nBuild it with: macos/app/build.sh", "There is no driver in /b. Choose a complete driver in the Driver tab."),
        (Job::Launch, 3, "The driver isn't built yet in /b.\nThere is no source to build here.", "There is no driver in /b. Choose a complete driver in the Driver tab."),
        (Job::Launch, 6, "The program ended at once.", "The program ended at once."),
        (Job::Stop, -1, "", "It ended without saying why (code -1)."),
    ] {
        t.l.mac.to.send(News::Done(job, code, text.into())).unwrap();
        t.frames(vec![]);
        assert_eq!(t.l.message, seen);
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn nothing_typed_is_lost_and_an_app_can_have_its_own_size() {
    let d = folder("kept");
    let _ = stand_ins(&d);
    let (a, b) = (d.join("a"), d.join("b"));
    for p in [&a, &b] {
        fs::copy("/usr/bin/true", p).unwrap();
    }
    let text = |p: &Path| p.display().to_string();
    let mut t = Try::new(&d, &d);
    t.status();
    t.drop_file(a.clone());
    // Typed and not left, then another app is dropped
    t.write(ARGUMENTS, "one two");
    t.drop_file(b.clone());
    assert_eq!((t.l.app_path.clone(), t.l.app_args.as_str()), (text(&b), ""));
    assert_eq!(load_config().mac.args[&text(&a)], "one two");
    // What can't be an app says so, and the field stays
    t.drop_file(d.clone());
    assert!(t.l.app_path == text(&b) && t.l.message.contains("is a folder"));
    // App Settings: arguments that were typed go in with the app, a size only counts for it
    t.click("App Settings");
    t.drop_file(a.clone());
    let dialog = t.l.app_settings.as_mut().unwrap();
    assert_eq!(dialog.apps[0].args, "one two");
    dialog.apps[0].percent = 70;
    dialog.apps[0].args = "three".into();
    // Cmd+Q with it open: asked once, then it closes
    assert!(!t.l.closing(false) && t.l.app_settings.as_ref().unwrap().note.is_some());
    t.frames(vec![]);
    t.click("Save");
    t.l.app_settings = None;
    fs::write(d.join("macos/app/launch.sh"), "echo \"size ${XRT_COMPOSITOR_SCALE_PERCENTAGE:-none} $*\"").unwrap();
    t.click("Launch app");
    t.finish();
    assert_eq!(t.l.message, format!("size none --simulated {}", text(&b)));
    t.drop_file(a.clone());
    assert_eq!(t.l.app_args, "three");
    t.click("Launch app");
    t.finish();
    assert_eq!(t.l.message, format!("size 70 --simulated {} three", text(&a)));
    // The same app with "~" for the home folder: its settings are found
    t.l.cfg.apps[0].path = store::full("~/an app");
    t.l.app_path = "~/an app".into();
    t.frames(vec![]);
    assert_eq!(t.l.app_args, "three");
    t.click("Launch app");
    t.finish();
    assert!(t.l.message.starts_with("size 70") && t.l.message.ends_with("~/an app three"), "{}", t.l.message);
    t.l.cfg.apps[0].path = text(&a);
    t.l.app_path = text(&a);
    t.frames(vec![]);
    // Cmd+Q in the middle of typing
    t.write("three", " four");
    assert!(t.l.closing(false) && t.l.quit);
    let again = Try::new(&d, &d);
    assert_eq!((again.l.app_path.clone(), app_settings::find(&again.l.cfg.apps, &text(&a)).unwrap().args.contains("four")), (text(&a), true));
    assert!(again.l.app_args.contains("four"));
    // macos.conf changed in an editor: shown, and only looking at it changes nothing in it
    fs::write(store::conf_file(), "# mine\nXRT_COMPOSITOR_SCALE_PERCENTAGE=73\n").unwrap();
    t.status();
    assert_eq!(t.l.cfg.render_scale, 75);
    t.click("Settings");
    t.click("Flat screen");
    assert_eq!(t.conf(), "# mine\nXRT_COMPOSITOR_SCALE_PERCENTAGE=73\nXRT_MACOS_FLAT=1\n");
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn arguments_belong_to_their_app() {
    let d = folder("arguments");
    let mut t = Try::new(&d, &d);
    let mut pick = |app: &str, args: Option<&str>| {
        t.l.app_path = app.into();
        t.frames(vec![]);
        if let Some(a) = args {
            t.l.app_args = a.into();
            t.frames(vec![]);
        }
        t.l.app_args.clone()
    };
    pick("", Some("first"));
    assert_eq!(pick("/a", None), "first");
    assert_eq!(pick("/b", Some("b")), "b");
    assert_eq!(pick("/a", None), "first");
    assert_eq!(pick("/c", None), "");
    assert_eq!(pick("/b", Some("")), "");
    assert_eq!(load_config().mac.args, BTreeMap::from([("/a".into(), "first".into())]));
    fs::remove_dir_all(d).unwrap();
}

/// A library that macOS takes, and ones it doesn't; the helper is this program, which only a real build has.
#[test]
fn checks_say_what_is_wrong() {
    let d = folder("checks");
    assert!(!checks::loading(Path::new("/usr/bin/true"), &d).ok, "no runtime file");
    fs::write(d.join(scripts::MANIFEST), r#"{"runtime":{"library_path":"lib/x.dylib"}}"#).unwrap();
    assert!(checks::loading(Path::new("/usr/bin/true"), &d).ok);
    let c = checks::loading(Path::new("/usr/bin/false"), &d);
    assert!(!c.ok && c.says.contains("can't load"));
    assert!(!checks::screens(false, 2).ok && !checks::screens(true, 0).ok && checks::screens(true, 1).ok);
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn what_can_be_an_app() {
    let d = folder("apps");
    fs::create_dir_all(d.join("Game.app")).unwrap();
    fs::write(d.join("notes.txt"), "").unwrap();
    fs::copy("/usr/bin/true", d.join("game.exe")).unwrap();
    assert!(super::check_app(Path::new("/usr/bin/true")).is_ok() && super::check_app(&d.join("Game.app")).is_ok());
    fs::write(d.join("Game.EXE"), "").unwrap(); // macos/pcvr.sh runs them; they needn't be executable
    assert!(super::check_app(&d.join("game.exe")).is_ok() && super::check_app(&d.join("Game.EXE")).is_ok());
    for no in ["notes.txt", "nothing", "."] {
        assert!(super::check_app(&d.join(no)).is_err(), "{no}");
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn options() {
    let run = |a: &[&str]| super::start(&[&["x"], a].concat().iter().map(|a| a.to_string()).collect::<Vec<_>>());
    assert_eq!((run(&[]), run(&["-psn_0_1"]), run(&["--help"]), run(&["--check"])), (None, None, Some(0), Some(1)));
    for no in [&["--background"][..], &["--status", "x"], &["--screenshot"], &["--screenshot", "f", "compile"], &["--screenshot", "f", "day", "1x1", "x"], &["x"]] {
        assert_eq!(run(no), Some(64), "{no:?}");
    }
}

/// With the real scripts, driver and app: DRIVERKIT_TEST_PROGRAM=/path/to/hello_xr [DRIVERKIT_TEST_ARGUMENTS="-g Metal"] cargo test real_run -- --ignored
/// A window with the simulated headset's picture shows for a few seconds. Uses the real state folder, so nothing may be
/// running, nor the service: a running one takes the launch through it.
#[test]
#[ignore]
fn real_run() {
    let d = folder("real run");
    let app = std::env::var("DRIVERKIT_TEST_PROGRAM").expect("DRIVERKIT_TEST_PROGRAM");
    let mut t = Try::new(&Path::new(env!("CARGO_MANIFEST_DIR")).join(".."), &d);
    t.status();
    assert!(t.sees("Stopped") && t.l.mac.status.as_ref().unwrap().built);
    t.write(APP, &app);
    t.write(ARGUMENTS, &std::env::var("DRIVERKIT_TEST_ARGUMENTS").unwrap_or("-g Vulkan2".into()));
    t.click("Launch app");
    t.finish();
    println!("{}", t.l.message);
    thread::sleep(Duration::from_secs(4));
    t.status();
    println!("{:?}", t.l.mac.status);
    assert!(t.sees("Running") && t.l.mac.status.as_ref().unwrap().in_use.contains("simulated"));
    t.click("Stop app");
    t.finish();
    println!("{}", t.l.message);
    assert!(t.sees("Stopped"));
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn controllers_as_macos_lists_them() {
    let one = |side: &str| format!("{{\n\"PlayStation VR2 Sense Controller ({side})\" : {{\n\"device_minorType\" : \"Gamepad\"\n}}\n}}\n");
    let list = |on: &str, off: &str| format!("\"device_connected\" : [\n{on}],\n\"device_not_connected\" : [\n{off}]\n");
    assert_eq!(super::sense_controllers(&list(&one("L"), &one("R"))), (Some(true), Some(false)));
    assert_eq!(super::sense_controllers(&list(&(one("L") + &one("R")), "")), (Some(true), Some(true)));
    // Paired twice, once with an old address: what is connected counts.
    assert_eq!(super::sense_controllers(&list(&one("L"), &one("L"))), (Some(true), None));
    assert_eq!(super::sense_controllers(&list("\"Magic Mouse\" : {\n}\n", "")), (None, None));
    assert_eq!(super::sense_controllers(""), (None, None));
}

/// As "macos/pcvr.sh list" says it: Wine isn't here, DXMT is, one version of it can't run on this Mac, Xrizer is being downloaded.
const TOOLS: &str = "wine|11.0_1|no|chosen|tested||fits|2026-04-16|185303032
wine|11.23-staging|no||||fits|2026-12-04|228346412
bridge|70a69b111fee|here|chosen|tested||fits|2026-12-21|8977556
dxmt|dc4a8220be45|here|chosen|tested|26|fits|2026-12-13|13243284
dxmt|9e55a0d52f23|here||||fits|2026-12-10|20440580
dxmt|bbe69aeb1a8d|no|||27|no|2026-12-20|13281852
vulkan|with-wine|here|chosen|tested||fits||0
vulkan|1.4.2|no||||fits|2026-07-24|59563008
xrizer|55e72993ef95|40|chosen|tested||fits|2026-12-21|13734116
rosetta|no";

#[test]
fn windows_tools_from_the_window() {
    let d = folder("tools").canonicalize().unwrap();
    let calls = stand_ins(&d);
    program(&d.join("macos/pcvr.sh"), "cd \"$(dirname \"$0\")\"; { printf pcvr; printf ' [%s]' \"$@\"; echo; } >>app/calls; echo Done.; [ \"$1\" != remove ]");
    let mut t = Try::new(&d, &d);
    t.l.tab = Tab::Compile;
    t.frames(vec![]);
    assert!(t.sees("Windows PCVR Tools") && t.sees("Looking..."));
    let tell = |t: &mut Try, text: &str| {
        t.l.mac.to.send(News::Tools(super::tools::read(text))).unwrap();
        t.frames(vec![]);
    };
    tell(&mut t, TOOLS);
    // Above all else in the tab, the tested versions shown
    let at = |t: &Try, text: &str| t.lines.iter().find(|l| l.0.contains(text)).unwrap_or_else(|| panic!("{text}")).1.top();
    assert!(at(&t, "Windows PCVR Tools") < at(&t, "PS VR2 driver"));
    for text in ["11.0_1, recommended", "Download (186 MB)", "2026-12-13 (dc4a822), recommended, downloaded", "In use", "40%", "Comes with Wine, recommended", "Rosetta isn't installed", "Download all (200 MB)"] {
        assert!(t.sees(text), "{text}");
    }
    assert!(!t.sees("Use recommended versions"));
    let last = || calls().lines().last().unwrap_or_default().to_string();
    t.click("Download (186 MB)");
    t.finish();
    assert_eq!(last(), "pcvr [take] [wine] [11.0_1]");
    t.click("Download all (200 MB)");
    t.finish();
    assert_eq!(last(), "pcvr [get-chosen]");
    // One that is downloaded is used at once
    t.click("2026-12-13 (dc4a822), recommended, downloaded");
    t.click("2026-12-10 (9e55a0d), downloaded");
    t.finish();
    assert_eq!(last(), "pcvr [use] [dxmt] [9e55a0d52f23]");
    // One that can't run here can't be picked
    let n = calls().lines().count();
    t.click("2026-12-13 (dc4a822), recommended, downloaded");
    assert!(t.sees("needs macOS 27"));
    t.click("2026-12-20 (bbe69ae), needs macOS 27");
    t.frames(vec![]);
    assert!(calls().lines().count() == n && t.l.mac.picks.is_empty());
    t.frames(vec![Event::Key { key: egui::Key::Escape, physical_key: None, pressed: true, repeat: false, modifiers: Default::default() }]);
    // Another one that isn't here: it can be downloaded, and is only used then
    t.click("11.0_1, recommended");
    t.click("11.23-staging");
    t.frames(vec![]);
    assert!(t.sees("Download (229 MB)") && calls().lines().count() == n);
    t.click("Download (229 MB)");
    t.finish();
    assert_eq!(last(), "pcvr [take] [wine] [11.23-staging]");
    // Another version than the tested one: the way back
    tell(&mut t, &TOOLS.replace("dxmt|dc4a8220be45|here|chosen", "dxmt|dc4a8220be45|here|").replace("9e55a0d52f23|here|", "9e55a0d52f23|here|chosen"));
    t.click("Use recommended versions");
    t.finish();
    assert_eq!(last(), "pcvr [use-tested]");
    t.click("Remove");
    t.finish();
    assert_eq!(last(), "pcvr [remove] [dxmt] [9e55a0d52f23]");
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn a_windows_program_from_the_window() {
    let d = folder("windows").canonicalize().unwrap();
    let calls = stand_ins(&d);
    // As launch.sh and status.sh say it
    let app = d.join("macos/app");
    let status = fs::read_to_string(app.join("status.sh")).unwrap().replace("'Program: /x is running (process 5).'", "\"Program: $(cat run) is running (process 5).\"");
    fs::write(app.join("status.sh"), status).unwrap();
    let launch = fs::read_to_string(app.join("launch.sh")).unwrap().replace("touch run", "for a; do echo \"$a\" >run; done");
    fs::write(app.join("launch.sh"), launch).unwrap();
    let game = d.join("My Game.EXE");
    fs::write(&game, "").unwrap();
    let mut t = Try::new(&d, &d);
    t.status();
    if let Ok(to) = std::env::var("DRIVERKIT_PICTURES") {
        (t.width, t.height) = (980.0, 1700.0);
        t.frames(vec![]);
        t.picture(&PathBuf::from(to).join("windows-launcher.png"));
        (t.width, t.height) = (980.0, 5000.0);
        t.frames(vec![]);
    }
    let at = |t: &Try, text: &str| t.lines.iter().find(|l| l.0 == text).unwrap_or_else(|| panic!("{text}")).1.top();
    assert!(at(&t, "Native macOS App: (Alloy, Crossover, etc.)") < at(&t, "Launch app") && at(&t, "Launch app") < at(&t, "Direct Windows Executable:"));
    t.click("Launch Windows app"); // nothing chosen: greyed
    assert!(calls().is_empty());
    // Dropped, it goes to its own launcher; the other one keeps its app
    t.write(APP, "/usr/bin/true");
    t.drop_file(game.clone());
    t.frames(vec![]);
    assert_eq!((t.l.cfg.mac.windows_app.as_str(), t.l.app_path.as_str()), (game.to_str().unwrap(), "/usr/bin/true"));
    t.click("Launch Windows app");
    t.finish();
    assert_eq!(calls().lines().last().unwrap(), format!("launch.sh [--graphics] [directx] [{}] ", game.display()));
    t.status();
    assert!(t.l.runs_windows());
    // Only its own Stop ends it
    let n = calls().lines().count();
    t.click("Stop app");
    assert!(t.l.mac.job.is_none() && calls().lines().count() == n);
    t.click("Stop Windows app");
    t.finish();
    assert!(calls().lines().last().unwrap().starts_with("stop.sh") && t.sees("End by force"));
    t.click("End by force");
    t.finish();
    t.status();
    t.click("Vulkan");
    t.click("Launch Windows app");
    t.finish();
    assert_eq!(calls().lines().last().unwrap(), format!("launch.sh [--graphics] [vulkan] [{}] ", game.display()));
    // Picked with Browse: only an .exe is taken
    for (p, taken) in [("/usr/bin/true", false), ("/a/other.exe", true)] {
        t.l.mac.pick_windows = true;
        t.l.picker.lock().unwrap().picked = Some((crate::PickFor::App, p.into()));
        t.frames(vec![]);
        assert_eq!(t.l.cfg.mac.windows_app == p, taken, "{p}");
        assert!(t.l.app_path == "/usr/bin/true" && !t.l.mac.pick_windows);
    }
    let kept: serde_json::Value = serde_json::from_str(&fs::read_to_string(store::config_path()).unwrap()).unwrap();
    assert!(kept["mac"]["windows_app"] == "/a/other.exe" && kept["mac"]["vulkan"] == true);
    // In the other launcher's field it is sent on to its own
    t.l.app_path = "/a/other.exe".into();
    t.l.launch_app();
    assert!(t.l.message.contains("Direct Windows Executable:"));
    fs::remove_dir_all(d).unwrap();
}
