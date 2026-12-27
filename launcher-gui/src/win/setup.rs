// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The setup program, and the window that uninstalls: one small window each. PSVR2-DriverKit-<version>-Windows-Setup.exe is this app with
//! a package's zip after its own end (windows/installer/make-installer.ps1). It unpacks that, installs it as the Driver tab
//! does, and registers the driver with SteamVR.

use super::{files, launcher::Task, local_app_data, package, shell, steamvr, tray, SERVICE};
use crate::{external_drivers, load_config, openvrpaths_file, runtime_problem, save_config, theme};
use eframe::egui;
use std::fs;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// Right after the program's own end; then the zip's size (8 bytes, the lowest first), its SHA-256 (32), and the zip.
const MARK: &[u8; 16] = b"DriverKit-setup1";
const HEAD: usize = 16 + 8 + 32;

/// The package in a setup program.
#[derive(Clone)]
struct Attached {
    exe: PathBuf,
    at: u64,
    size: u64,
    sha256: String,
}

const CUT_OFF: &str = "This setup file isn't complete or was damaged. Download it again. Nothing was changed.";

/// Where a program ends, by its own list of parts: what comes after that isn't its own.
fn end_of_program(f: &mut fs::File) -> Option<u64> {
    let mut b = vec![];
    f.by_ref().take(8192).read_to_end(&mut b).ok()?;
    let number = |at: usize, n: usize| Some(b.get(at..at + n)?.iter().rev().fold(0usize, |v, b| v << 8 | *b as usize));
    let pe = number(0x3C, 4)?;
    if b.get(..2)? != b"MZ" || b.get(pe..pe + 4)? != b"PE\0\0" {
        return None;
    }
    let first = pe + 24 + number(pe + 20, 2)?;
    (0..number(pe + 6, 2)?).map(|i| Some((number(first + 40 * i + 16, 4)? + number(first + 40 * i + 20, 4)?) as u64)).collect::<Option<Vec<_>>>()?.into_iter().max()
}

impl Attached {
    /// None: @p exe is the app alone.
    fn of(exe: &Path) -> Option<Attached> {
        let mut f = fs::File::open(exe).ok()?;
        let end = end_of_program(&mut f)?;
        let mut head = [0u8; HEAD];
        f.seek(SeekFrom::Start(end)).ok()?;
        f.read_exact(&mut head).ok()?;
        let size = u64::from_le_bytes(head[16..24].try_into().ok()?);
        (&head[..16] == MARK).then(|| Attached { exe: exe.into(), at: end + HEAD as u64, size, sha256: head[24..].iter().map(|b| format!("{b:02x}")).collect() })
    }

    fn zip(&self) -> std::io::Result<impl Read> {
        let mut f = fs::File::open(&self.exe)?;
        f.seek(SeekFrom::Start(self.at))?;
        Ok(f.take(self.size))
    }

    /// Checked before anything is written.
    fn check(&self) -> Result<(), String> {
        let whole = fs::metadata(&self.exe).is_ok_and(|m| m.len() == self.at + self.size);
        let sum = self.zip().and_then(package::hash).map_err(|e| format!("{}: {e}", self.exe.display()))?;
        if whole && sum == self.sha256 { Ok(()) } else { Err(CUT_OFF.into()) }
    }

    fn unpack_to(&self, file: &Path) -> Result<(), String> {
        self.zip().and_then(|mut z| std::io::copy(&mut z, &mut fs::File::create(file)?)).map(|_| ()).map_err(|e| format!("{}: {e}. Nothing was changed.", file.display()))
    }
}

/// Why nothing can be installed or removed now, whoever has the driver open.
fn in_use() -> Option<&'static str> {
    if steamvr::runs() {
        Some("Close SteamVR first.")
    } else if !super::process_ids(SERVICE).is_empty() {
        Some("Press Stop Monado OpenXR in DriverKit first.")
    } else {
        package::in_use()
    }
}

/// Installs @p from into @p to and registers it with SteamVR. @p shown: the other PS VR2 drivers the user was told of.
fn install(from: &Attached, to: &Path, shown: &[String], task: &Task) -> Result<String, String> {
    if let Some(why) = in_use() {
        return Err(why.into());
    }
    task.say("Checking the setup file");
    from.check()?;
    // Such a name is swept up by DriverKit's next start, if this is cut off.
    let zip = package::beside(&local_app_data().join("PSVR2-DriverKit").join("setup.zip")).map_err(|e| format!("{}: {e}", local_app_data().display()))?;
    let done = from.unpack_to(&zip).and_then(|_| package::install_zip(&zip, to, None, task));
    let _ = fs::remove_file(&zip);
    let done = done?;
    // The app's Driver tab looks there.
    let mut cfg = load_config();
    cfg.install_dir = to.display().to_string();
    (cfg.monado_build, cfg.test_kit) = (to.display().to_string(), to.join("kit").display().to_string());
    let _ = save_config(&cfg);
    Ok(format!("{done}\n{}", register(to, shown)))
}

/// What came of it. The files are installed whatever it is.
fn register(to: &Path, shown: &[String]) -> String {
    let later = |why: &str| format!("The driver isn't registered with SteamVR yet: {why} Then open DriverKit and press \"Register our driver\" on its Driver tab.");
    if !openvrpaths_file().is_file() {
        return later("SteamVR isn't installed, or was never started. Install it in Steam and start it once.");
    }
    // A session that was cut off comes first.
    match steamvr::put_back(&to.join("kit").join("launch-steamvr.ps1"), &steamvr::runs) {
        steamvr::Put::Nothing | steamvr::Put::Back => {}
        steamvr::Put::Later(why) | steamvr::Put::Failed(why) | steamvr::Put::ByHand(why) => return later(&why),
    }
    match steamvr::register(&to.join("steamvr-monado-psvr2"), shown, &steamvr::runs) {
        steamvr::Registered::Done(..) => {
            let problem = external_drivers().ok().and_then(|(v, _)| runtime_problem(&v)).map(|p| format!(" {p}"));
            format!("The driver is registered with SteamVR.{}", problem.unwrap_or_default())
        }
        steamvr::Registered::Ask(_) => later("another PS VR2 driver was registered just now."),
        steamvr::Registered::No(why) => later(&why),
    }
}

/*
 * The window.
 */

enum What {
    Install(Attached),
    /// The folder.
    Remove(PathBuf),
}

struct Small {
    what: What,
    dir: String,
    /// Uninstall keeps the settings and logs.
    keep: bool,
    task: Task,
    /// DriverKit's own (tray::Pipe), so that none starts meanwhile. None: one is open.
    door: Option<tray::Pipe>,
    door_name: String,
    picked: Arc<Mutex<(bool, Option<PathBuf>)>>,
    /// Looked at once a second: what has to be closed, and the PS VR2 drivers on SteamVR's list.
    looked: Option<Instant>,
    busy: Option<&'static str>,
    others: Vec<String>,
}

const OPEN: &str = "DriverKit is open. Right-click its icon near the clock and press Quit.";

impl Small {
    fn new(what: What, door_name: String) -> Small {
        let dir = match &what {
            What::Install(_) => shell::installed_in().filter(|d| Path::new(d).join(package::MANIFEST).is_file()).unwrap_or_else(crate::default_install_dir),
            What::Remove(d) => d.display().to_string(),
        };
        Small { what, dir, keep: true, task: Task::default(), door: None, door_name, picked: Default::default(), looked: None, busy: None, others: vec![] }
    }

    fn look(&mut self) {
        if self.looked.is_some_and(|t| t.elapsed() < Duration::from_secs(1)) {
            return;
        }
        self.looked = Some(Instant::now());
        if self.door.is_none() {
            self.door = tray::Pipe::first(&self.door_name);
        }
        self.busy = in_use().or(self.door.is_none().then_some(OPEN));
        let list = external_drivers().map(|(_, l)| l).unwrap_or_default();
        self.others = steamvr::others(&list, &Path::new(self.dir.trim()).join("steamvr-monado-psvr2"));
    }

    fn draw(&mut self, ui: &mut egui::Ui) {
        let running = self.task.see(|w| w.running);
        if !running {
            self.look();
        }
        ui.ctx().request_repaint_after(Duration::from_millis(if running { 100 } else { 1000 }));
        theme::paint_background(ui);
        egui::ScrollArea::vertical().show(ui, |ui| {
            egui::Frame::new().inner_margin(egui::Margin::same(24)).show(ui, |ui| {
                ui.set_width(ui.available_width());
                match self.task.see(|w| w.result.clone()) {
                    Some(Ok(said)) => self.done(ui, &said),
                    _ if matches!(self.what, What::Install(_)) => self.ask_to_install(ui, running),
                    _ => self.ask_to_remove(ui, running),
                }
            });
        });
    }

    fn title(ui: &mut egui::Ui, text: &str) {
        ui.label(egui::RichText::new(text).font(theme::bold(20.0)));
        ui.add_space(8.0);
    }

    /// What went wrong the last time, what has to be closed, or how far it is.
    fn state(&self, ui: &mut egui::Ui, running: bool) {
        ui.add_space(6.0);
        if running {
            let (done, total) = self.task.see(|w| (w.done, w.total));
            let part = if total > 0 { done as f32 / total as f32 } else { 0.0 };
            ui.add(egui::ProgressBar::new(part).fill(theme::PS_BLUE).corner_radius(egui::CornerRadius::same(6)));
            return;
        }
        if let Some(Err(e)) = self.task.see(|w| w.result.clone()) {
            ui.colored_label(theme::FAULT, e);
        }
        if let Some(why) = self.busy {
            ui.colored_label(theme::FAULT, why);
        }
    }

    fn ask_to_install(&mut self, ui: &mut egui::Ui, running: bool) {
        Self::title(ui, "Install PSVR2-DriverKit");
        if let Some(d) = self.picked.lock().unwrap().1.take() {
            self.dir = d.display().to_string();
            self.looked = None;
        }
        ui.horizontal(|ui| {
            let w = (ui.available_width() - 110.0).max(200.0);
            ui.add_enabled(!running, egui::TextEdit::singleline(&mut self.dir).desired_width(w));
            let picking = self.picked.lock().unwrap().0;
            if ui.add_enabled(!running && !picking, egui::Button::new("Browse...")).clicked() {
                self.browse(ui.ctx());
            }
        });
        theme::note(ui, "This also registers the driver with SteamVR.");
        for o in &self.others {
            let what = if steamvr::is_a_copy_of_ours(o) { format!("It takes the place of the DriverKit driver in {o}.") } else { "Sony's PS VR2 driver will be switched off in SteamVR. Uninstalling puts it back.".into() };
            ui.label(what);
        }
        self.state(ui, running);
        ui.add_space(8.0);
        if ui.add_enabled(!running && self.busy.is_none(), theme::primary("Install")).clicked() {
            let What::Install(from) = &self.what else { return };
            let (from, to, shown) = (from.clone(), PathBuf::from(self.dir.trim()), self.others.clone());
            self.task.start("Installing", true, move |t| install(&from, &to, &shown, t));
        }
    }

    fn browse(&self, ctx: &egui::Context) {
        self.picked.lock().unwrap().0 = true;
        let (picked, ctx, dir) = (self.picked.clone(), ctx.clone(), self.dir.clone());
        std::thread::spawn(move || {
            // A folder with other things in it can't be used: one of our own in it.
            let d = rfd::FileDialog::new().set_directory(dir).pick_folder().map(|d| {
                let other = !d.join(package::MANIFEST).is_file() && fs::read_dir(&d).is_ok_and(|mut e| e.next().is_some());
                if other { d.join("PSVR2-DriverKit") } else { d }
            });
            *picked.lock().unwrap() = (false, d);
            ctx.request_repaint();
        });
    }

    fn ask_to_remove(&mut self, ui: &mut egui::Ui, running: bool) {
        Self::title(ui, "Uninstall PSVR2-DriverKit?");
        ui.label(format!("This removes it from {}, and puts SteamVR's driver and settings back as they were before it.", self.dir));
        let aside = steamvr::set_aside();
        if let Some(steps) = steamvr::by_hand(&aside) {
            ui.colored_label(theme::FAULT, format!("Do this first: {steps}"));
        }
        ui.add_enabled(!running, egui::Checkbox::new(&mut self.keep, "Keep my DriverKit settings and logs"));
        self.state(ui, running);
        ui.add_space(8.0);
        ui.horizontal(|ui| {
            if ui.add_enabled(!running && self.busy.is_none(), theme::primary("Uninstall")).clicked() {
                let (dir, keep) = (PathBuf::from(&self.dir), self.keep);
                self.task.start("Uninstalling", true, move |t| match in_use() {
                    Some(why) => Err(why.into()),
                    None => package::uninstall(&dir, &aside, keep, t),
                });
            }
            if ui.add_enabled(!running, egui::Button::new("Cancel")).clicked() {
                ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
            }
        });
    }

    fn done(&mut self, ui: &mut egui::Ui, said: &str) {
        let installed = matches!(self.what, What::Install(_));
        Self::title(ui, if installed { "Installed" } else { "Uninstalled" });
        for line in said.lines() {
            ui.label(line);
        }
        ui.add_space(14.0);
        ui.horizontal(|ui| {
            if installed && ui.add(theme::primary("Open DriverKit")).clicked() {
                self.door = None; // it takes it
                let dir = PathBuf::from(self.dir.trim());
                let _ = Command::new(dir.join(package::APP)).current_dir(&dir).spawn();
                ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
            }
            if ui.button("Close").clicked() {
                ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
            }
        });
    }
}

struct Window(Small);

impl eframe::App for Window {
    fn ui(&mut self, ui: &mut egui::Ui, _: &mut eframe::Frame) {
        // Not in the middle of it.
        if self.0.task.changes_files() && ui.ctx().input(|i| i.viewport().close_requested()) {
            ui.ctx().send_viewport_cmd(egui::ViewportCommand::CancelClose);
        }
        self.0.draw(ui);
    }
}

/// main: this program is a setup, or was started to uninstall. None: neither, it's DriverKit.
pub fn run(args: &[String]) -> Option<eframe::Result<()>> {
    let exe = std::env::current_exe().ok()?;
    let what = if args.iter().any(|a| a == shell::UNINSTALL) {
        let dir = exe.parent()?.to_path_buf();
        let _ = files::recover(&dir); // an uninstall that was cut off: its list comes back
        What::Remove(dir)
    } else {
        What::Install(Attached::of(&exe)?)
    };
    let (title, removes) = match &what {
        What::Install(_) => ("PSVR2-DriverKit Setup", None),
        What::Remove(d) => ("Uninstall PSVR2-DriverKit", Some(d.clone())),
    };
    let icon = eframe::icon_data::from_png_bytes(include_bytes!("../../assets/icon/256.png")).unwrap_or_default();
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([640.0, 320.0]).with_min_inner_size([480.0, 260.0]).with_title(title).with_app_id("PSVR2-DriverKit").with_icon(icon),
        centered: true,
        ..Default::default()
    };
    let small = Small::new(what, tray::socket_path().to_string_lossy().into());
    let r = eframe::run_native(
        title,
        options,
        Box::new(move |cc| {
            theme::install(&cc.egui_ctx);
            Ok(Box::new(Window(small)))
        }),
    );
    if let Some(dir) = removes {
        package::clean_after_us(&dir);
    }
    Some(r)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::win::driver_tab::tests::{click, draw, screen};
    use crate::win::package::{hash_of, tests::{make, Home, ONE}, Package};
    use crate::win::{files, tests::PROFILE};

    /// A setup program as make-installer.ps1 makes one, of a stand-in for the app and a package with these files.
    fn setup(h: &Home, version: &str) -> PathBuf {
        let dir = h.1.join(format!("PSVR2-DriverKit-{version}"));
        make(&dir, version, &[&ONE[..], &[("steamvr-monado-psvr2/driver.vrdrivermanifest", "{}"), ("steamvr-monado-psvr2/bin/win64/driver_monado_psvr2.dll", version)]].concat());
        let (windows, zip) = (PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join("System32"), h.1.join(format!("{version}.zip")));
        assert!(Command::new(windows.join("tar.exe")).args(["-a", "-cf"]).arg(&zip).arg("-C").arg(&h.1).arg(dir.file_name().unwrap()).status().unwrap().success());
        let ping = windows.join("ping.exe");
        let mut app = fs::read(&ping).unwrap();
        app.truncate(end_of_program(&mut fs::File::open(&ping).unwrap()).unwrap() as usize);
        let (zip, sum) = (fs::read(&zip).unwrap(), hash_of(&zip).unwrap());
        let sum = (0..32).map(|i| u8::from_str_radix(&sum[2 * i..2 * i + 2], 16).unwrap());
        app.extend(MARK.iter().copied().chain((zip.len() as u64).to_le_bytes()).chain(sum));
        app.extend(zip);
        let exe = h.1.join(format!("{version}-setup.exe"));
        fs::write(&exe, app).unwrap();
        exe
    }

    fn window(what: What) -> Small {
        let mut s = Small::new(what, format!(r"\\.\pipe\psvr2-dk-setup-test-{}", std::process::id()));
        s.busy = None;
        s
    }

    fn wait(s: &Small) -> Result<String, String> {
        let t0 = Instant::now();
        loop {
            if let Some(r) = s.task.see(|w| w.result.clone()) {
                return r;
            }
            assert!(t0.elapsed() < Duration::from_secs(60));
            std::thread::sleep(Duration::from_millis(20));
        }
    }

    fn says(s: &mut Small) -> String {
        let ctx = screen();
        let mut part = |ui: &mut egui::Ui| s.draw(ui);
        draw(&ctx, vec![], &mut part);
        draw(&ctx, vec![], &mut part).into_iter().map(|(t, _)| t).collect::<Vec<_>>().join("\n")
    }

    /// The whole of it through the windows: with Sony's driver there, into a folder of the user's, over an older one, and off again.
    #[test]
    fn installed_and_uninstalled_by_the_windows() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("setup");
        let sony = h.1.join(r"PlayStation VR2 App\SteamVR_Plug-In").display().to_string();
        fs::create_dir_all(&sony).unwrap();
        let to = h.1.join("my folder").join("DK");
        for version in ["0.5", "0.6"] {
            if version == "0.5" {
                steamvr::tests::listed(&[&sony, r"C:\other\driver"]);
            }
            let mut s = window(What::Install(Attached::of(&setup(&h, version)).unwrap()));
            if version == "0.5" {
                assert_eq!(s.dir, crate::default_install_dir());
                s.dir = to.display().to_string();
            }
            assert_eq!(s.dir, to.display().to_string(), "the installed one's");
            let said = says(&mut s);
            assert_eq!(said.contains("Sony's PS VR2 driver will be switched off in SteamVR. Uninstalling puts it back."), version == "0.5", "{said}");
            click(&screen(), "Install", &mut |ui| s.draw(ui));
            let done = wait(&s).unwrap();
            assert!(done.contains("The driver is registered with SteamVR."), "{done}");
            assert!(says(&mut s).contains("Open DriverKit"));
            let p = Package::read(&to).unwrap();
            assert!(p.version == version && p.problems(&to, &|_, _| {}).is_empty());
            assert_eq!(external_drivers().unwrap().1, [r"C:\other\driver".to_string(), to.join("steamvr-monado-psvr2").display().to_string()]);
            assert_eq!(load_config().install_dir, to.display().to_string());
            let left = files::tests::all(&crate::config_dir());
            assert!(left.iter().all(|(p, _)| !p.contains("unpacked") && !p.contains(".part")), "{left:?}");
        }
        let mut s = window(What::Remove(to.clone()));
        assert!(says(&mut s).contains("Keep my DriverKit settings and logs"));
        click(&screen(), "Uninstall", &mut |ui| s.draw(ui));
        let done = wait(&s).unwrap();
        assert!(done.contains("was removed") && done.contains("is on in SteamVR again"), "{done}");
        assert!(!to.exists() && shell::installed_in().is_none());
        assert_eq!(external_drivers().unwrap().1, [sony, r"C:\other\driver".into()]);
    }

    /// Cut short, or changed: said, and nothing is there but what was. The app alone is no setup.
    #[test]
    fn a_damaged_setup_changes_nothing() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("damaged setup");
        assert!(Attached::of(&std::env::current_exe().unwrap()).is_none());
        let exe = setup(&h, "0.5");
        let whole = fs::read(&exe).unwrap();
        let mut changed = whole.clone();
        *changed.last_mut().unwrap() ^= 1;
        let at = Attached::of(&exe).unwrap().at as usize;
        for bytes in [&whole[..whole.len() - 1], &whole[..at + 1], &changed[..], &[&whole[..], b"more"].concat()] {
            fs::write(&exe, bytes).unwrap();
            let e = install(&Attached::of(&exe).unwrap(), &h.1.join("to"), &[], &Task::default()).unwrap_err();
            assert_eq!(e, CUT_OFF);
            assert!(!h.1.join("to").exists() && !local_app_data().exists());
        }
    }

    /// No SteamVR: the files are installed all the same. DriverKit open: nothing can be pressed.
    #[test]
    fn without_steamvr_and_while_driverkit_is_open() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("no steamvr");
        let from = Attached::of(&setup(&h, "0.5")).unwrap();
        let mut s = window(What::Install(from.clone()));
        let open = tray::Pipe::first(&s.door_name).unwrap();
        assert!(says(&mut s).contains(OPEN));
        click(&screen(), "Install", &mut |ui| s.draw(ui));
        assert!(s.task.see(|w| !w.running && w.result.is_none()));
        drop(open);
        let said = install(&from, &h.1.join("to"), &[], &Task::default()).unwrap();
        assert!(said.contains("is installed in") && said.contains("SteamVR isn't installed") && !openvrpaths_file().exists(), "{said}");
    }
}
