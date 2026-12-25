// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! What a driver package can't bring along, looked at without opening the headset or a controller: Sony's driver for the
//! headset, the Visual C++ libraries, a graphics driver with Vulkan, Bluetooth. Each with what to do about it.

use super::{bluetooth_devices, bt_controllers, text, wide};
use std::ffi::{c_char, c_void};
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use windows_sys::Win32::Devices::Bluetooth::{BluetoothFindFirstRadio, BluetoothFindRadioClose, BLUETOOTH_FIND_RADIO_PARAMS};
use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
use windows_sys::Win32::Foundation::{CloseHandle, FreeLibrary};
use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32};
use windows_sys::Win32::UI::Shell::ShellExecuteW;
use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;

#[derive(Clone, Debug, PartialEq)]
pub struct Check {
    pub name: &'static str,
    /// None: can't be said now.
    pub ok: Option<bool>,
    pub says: String,
    /// What to do, unless it's fine.
    pub fix: &'static str,
    /// Something to know, also when it's fine. It stops nothing.
    pub note: Option<&'static str>,
    /// A button that opens where that's done: its name and address.
    pub open: Option<(&'static str, &'static str)>,
}

/// @p driver: the installed driver's folder.
pub fn all(driver: &Path) -> Vec<Check> {
    vec![headset(&interface_drivers()), libraries(&driver.join("bin"), &system32()), vulkan(vulkan_devices()), bluetooth(has_bluetooth(), bt_controllers())]
}

fn system32() -> PathBuf {
    std::env::var_os("SystemRoot").map_or_else(|| PathBuf::from(r"C:\Windows"), PathBuf::from).join("System32")
}

/// Opens an address with the program Windows has for it.
pub fn open(address: &str) {
    let (verb, address) = (wide("open"), wide(address));
    // SAFETY: valid texts for the time of the call.
    unsafe { ShellExecuteW(null_mut(), verb.as_ptr(), address.as_ptr(), null(), null(), SW_SHOWNORMAL) };
}

/// The interfaces our driver opens (interface_list in psvr2.c).
const INTERFACES: [&str; 7] = ["03", "05", "06", "07", "08", "09", "0A"];

/// For each of them, the driver Windows last had on it; also with the headset unplugged. None: Windows never saw it.
fn interface_drivers() -> Vec<Option<String>> {
    let filter = wide("USB");
    let mut len = 0;
    // SAFETY: buffers with the lengths that are passed.
    let devices = unsafe {
        if CM_Get_Device_ID_List_SizeW(&mut len, filter.as_ptr(), CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS {
            return vec![None; INTERFACES.len()];
        }
        let mut buf = vec![0u16; len as usize];
        if CM_Get_Device_ID_ListW(filter.as_ptr(), buf.as_mut_ptr(), len, CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS {
            return vec![None; INTERFACES.len()];
        }
        super::texts(&buf)
    };
    let of = |i: &str| {
        let drivers: Vec<String> = devices.iter().filter(|d| is_interface(d, i)).map(|d| driver_of(d)).collect();
        // One entry per port it was plugged into: all have to be right, so the first that isn't counts.
        drivers.iter().find(|d| !d.eq_ignore_ascii_case("WinUSB")).or(drivers.first()).cloned()
    };
    INTERFACES.iter().map(|i| of(i)).collect()
}

/// Whether device @p id is the headset's interface @p i. Windows writes these in capitals or not: MI_0A, MI_0a.
fn is_interface(id: &str, i: &str) -> bool {
    id.to_ascii_uppercase().starts_with(&format!("USB\\VID_054C&PID_0CDE&MI_{}\\", i.to_ascii_uppercase()))
}

/// The driver (service) of a device Windows knows; empty: none.
fn driver_of(device: &str) -> String {
    let id = wide(device);
    let (mut node, mut buf, mut size) = (0, [0u16; 128], 256u32);
    // SAFETY: a valid ID, and a buffer of the size that is passed.
    unsafe {
        if CM_Locate_DevNodeW(&mut node, id.as_ptr(), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS
            || CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, null_mut(), buf.as_mut_ptr() as *mut c_void, &mut size, 0) != CR_SUCCESS
        {
            return String::new();
        }
    }
    text(&buf)
}

fn headset(drivers: &[Option<String>]) -> Check {
    let good = drivers.iter().flatten().filter(|d| d.eq_ignore_ascii_case("WinUSB")).count();
    let known = drivers.iter().flatten().count();
    let (ok, says) = if known == 0 {
        (None, "The headset was never plugged into this PC, so this can't be checked yet.".to_string())
    } else if good == drivers.len() {
        (Some(true), "Windows has Sony's USB driver on the headset.".to_string())
    } else {
        (Some(false), format!("Only {good} of the {} parts of the headset we need have Sony's USB driver.", drivers.len()))
    };
    Check {
        name: "Headset driver",
        ok,
        says,
        fix: "Install the PlayStation VR2 App from Steam, plug the headset in and turn it on once with the app open: that puts Sony's USB driver on it. Keep the app installed.",
        note: None,
        open: Some(("Open in Steam", "steam://install/2580190")),
    }
}

/// What our programs are linked with (dumpbin /dependents), beside what the package has anyway.
pub const LIBRARIES: [&str; 6] = ["msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll", "vcruntime140.dll", "vcruntime140_1.dll", "concrt140.dll"];

fn libraries(bin: &Path, system: &Path) -> Check {
    let beside = LIBRARIES.iter().all(|l| bin.join(l).is_file());
    let missing: Vec<&str> = LIBRARIES.into_iter().filter(|l| !bin.join(l).is_file() && !system.join(l).is_file()).collect();
    Check {
        name: "Visual C++ libraries",
        ok: Some(missing.is_empty()),
        says: match (beside, missing.is_empty()) {
            (true, _) => "In the driver's folder.".into(),
            (_, true) => "Installed in Windows.".into(),
            _ => format!("Missing: {}.", missing.join(", ")),
        },
        fix: "Repair the driver (above), or install Microsoft's Visual C++ Redistributable (x64).",
        note: None,
        open: Some(("Get it from Microsoft", "https://aka.ms/vs/17/release/vc_redist.x64.exe")),
    }
}

/// NVIDIA's number as the maker of a PCI device.
const NVIDIA: u32 = 0x10DE;

/// @p devices: maker and name of each.
fn vulkan(devices: Result<Vec<(u32, String)>, String>) -> Check {
    // Without any card in the list the maker isn't known.
    let other = devices.as_ref().is_ok_and(|d| !d.is_empty() && d.iter().all(|(maker, _)| *maker != NVIDIA));
    let (ok, says) = match devices {
        Ok(d) if !d.is_empty() => (true, format!("Vulkan works on: {}.", d.into_iter().map(|(_, name)| name).collect::<Vec<_>>().join(", "))),
        Ok(_) => (false, "No graphics card with a Vulkan driver.".into()),
        Err(e) => (false, e),
    };
    Check {
        name: "Graphics driver",
        ok: Some(ok),
        says,
        fix: "Install the newest graphics driver from NVIDIA, AMD or Intel. The one Windows installs by itself can lack Vulkan.",
        note: other.then_some("None of these is an NVIDIA card. On Windows only NVIDIA cards are supported for now: the driver has never run on another one with a PS VR2. You can install and start it all the same, as a tester: testing-amd-intel.md in the kit folder says how."),
        open: None,
    }
}

/// The graphics cards Vulkan has a driver for, by maker and name, asked of Windows' own Vulkan loader.
fn vulkan_devices() -> Result<Vec<(u32, String)>, String> {
    /// VkInstanceCreateInfo
    #[repr(C)]
    struct Create {
        kind: i32,
        next: *const c_void,
        flags: u32,
        app: *const c_void,
        layers: u32,
        layer_names: *const c_void,
        extensions: u32,
        extension_names: *const c_void,
    }
    type CreateInstance = unsafe extern "system" fn(*const Create, *const c_void, *mut *mut c_void) -> i32;
    type Enumerate = unsafe extern "system" fn(*mut c_void, *mut u32, *mut *mut c_void) -> i32;
    type Properties = unsafe extern "system" fn(*mut c_void, *mut u64);
    type Destroy = unsafe extern "system" fn(*mut c_void, *const c_void);
    // SAFETY: Vulkan 1.0's functions with their own types, as vulkan_core.h has them; every pointer is valid for its call.
    unsafe {
        let lib = LoadLibraryExW(wide("vulkan-1.dll").as_ptr(), null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32);
        if lib.is_null() {
            return Err("Windows has no Vulkan (vulkan-1.dll).".into());
        }
        let find = |name: &[u8]| GetProcAddress(lib, name.as_ptr()).ok_or("Windows' Vulkan is damaged.".to_string());
        let run = || -> Result<Vec<(u32, String)>, String> {
            let create: CreateInstance = std::mem::transmute(find(b"vkCreateInstance\0")?);
            let enumerate: Enumerate = std::mem::transmute(find(b"vkEnumeratePhysicalDevices\0")?);
            let properties: Properties = std::mem::transmute(find(b"vkGetPhysicalDeviceProperties\0")?);
            let destroy: Destroy = std::mem::transmute(find(b"vkDestroyInstance\0")?);
            let info = Create { kind: 1, next: null(), flags: 0, app: null(), layers: 0, layer_names: null(), extensions: 0, extension_names: null() };
            let mut instance = null_mut();
            let e = create(&info, null(), &mut instance);
            if e != 0 {
                return Err(format!("Vulkan doesn't start (error {e})."));
            }
            let (mut n, mut cards) = (16u32, [null_mut::<c_void>(); 16]);
            let e = enumerate(instance, &mut n, cards.as_mut_ptr());
            let names = cards[..if e >= 0 { n as usize } else { 0 }].iter().map(|c| {
                // VkPhysicalDeviceProperties: 824 bytes, the maker at 8, the type at 16 (4: a processor, no card), the name (256) at 20.
                let mut p = [0u64; 256];
                properties(*c, p.as_mut_ptr());
                let p = p.as_ptr() as *const u8;
                (*(p.add(16) as *const u32), *(p.add(8) as *const u32), std::ffi::CStr::from_ptr(p.add(20) as *const c_char).to_string_lossy().to_string())
            });
            let names = names.filter(|(kind, ..)| *kind != 4).map(|(_, maker, name)| (maker, name)).collect();
            destroy(instance, null());
            Ok(names)
        };
        let r = run();
        FreeLibrary(lib);
        r
    }
}

fn has_bluetooth() -> bool {
    let p = BLUETOOTH_FIND_RADIO_PARAMS { dwSize: size_of::<BLUETOOTH_FIND_RADIO_PARAMS>() as u32 };
    let mut radio = null_mut();
    // SAFETY: the structure has its size; both handles are closed.
    unsafe {
        let search = BluetoothFindFirstRadio(&p, &mut radio);
        if search.is_null() {
            return !bluetooth_devices().is_empty();
        }
        CloseHandle(radio);
        BluetoothFindRadioClose(search);
    }
    true
}

fn bluetooth(adapter: bool, controllers: (Option<bool>, Option<bool>)) -> Check {
    let (ok, says) = match controllers {
        _ if !adapter => (false, "Bluetooth is off, or this PC has none.".to_string()),
        (Some(_), Some(_)) => (true, "Both Sense controllers are paired.".into()),
        (None, None) => (false, "The Sense controllers aren't paired.".into()),
        (l, _) => (false, format!("The {} Sense controller isn't paired.", if l.is_none() { "left" } else { "right" })),
    };
    Check {
        name: "Controllers",
        ok: Some(ok),
        says,
        fix: "In Windows' Bluetooth settings, choose Add device. On the left controller hold PS and Create, on the right one PS and Options, until the light blinks, then pick it in the list.",
        note: None,
        open: Some(("Bluetooth settings", "ms-settings:bluetooth")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_headsets_driver() {
        let w = |s: &str| Some(s.to_string());
        assert_eq!(headset(&vec![None; 7]).ok, None);
        assert_eq!(headset(&vec![w("WINUSB"); 7]).ok, Some(true));
        let mut one_wrong = vec![w("WinUSB"); 7];
        one_wrong[2] = w("usbccgp");
        let c = headset(&one_wrong);
        assert!(c.ok == Some(false) && c.says.contains("6 of the 7"), "{}", c.says);
        one_wrong[2] = None;
        assert_eq!(headset(&one_wrong).ok, Some(false));
    }

    #[test]
    fn the_headsets_interfaces() {
        for id in [r"USB\VID_054C&PID_0CDE&MI_0A\7&2ef838e5&1&000A", r"USB\VID_054C&PID_0CDE&MI_0a\7&2ef838e5&1&000a", r"usb\vid_054c&pid_0cde&mi_0a\7"] {
            assert!(is_interface(id, "0A") && is_interface(id, "0a") && !is_interface(id, "0B"), "{id}");
        }
        assert!(!is_interface(r"USB\VID_054C&PID_0CDE\6&35844985&0&5", "00"));
    }

    #[test]
    fn visual_c_libraries() {
        let d = std::env::temp_dir().join(format!("dk-crt-{}", std::process::id()));
        let (bin, sys) = (d.join("bin"), d.join("sys"));
        std::fs::create_dir_all(&bin).unwrap();
        std::fs::create_dir_all(&sys).unwrap();
        assert!(libraries(&bin, &sys).says.contains("concrt140.dll"));
        LIBRARIES.iter().for_each(|l| std::fs::write(sys.join(l), "").unwrap());
        assert_eq!(libraries(&bin, &sys).says, "Installed in Windows.");
        LIBRARIES.iter().for_each(|l| std::fs::write(bin.join(l), "").unwrap());
        assert_eq!(libraries(&bin, &d).says, "In the driver's folder.");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn controllers_and_graphics() {
        assert_eq!(bluetooth(false, (None, None)).ok, Some(false));
        assert_eq!(bluetooth(true, (Some(false), Some(true))).ok, Some(true));
        assert!(bluetooth(true, (Some(false), None)).says.contains("right"));
        assert_eq!((vulkan(Ok(vec![])).ok, vulkan(Err("x".into())).ok, vulkan(Ok(vec![(NVIDIA, "Card".into())])).ok), (Some(false), Some(false), Some(true)));
    }

    /// Only a note, and only when it's known that there is no NVIDIA card.
    #[test]
    fn a_card_that_isnt_supported_yet() {
        let cards = |makers: &[u32]| vulkan(Ok(makers.iter().map(|m| (*m, format!("Card {m:X}"))).collect()));
        let (amd, intel) = (0x1002, 0x8086);
        for makers in [&[amd][..], &[intel], &[amd, intel]] {
            let c = cards(makers);
            assert!(c.ok == Some(true) && c.note.is_some_and(|n| n.contains("only NVIDIA cards are supported for now")), "{c:?}");
        }
        for makers in [&[][..], &[NVIDIA], &[amd, NVIDIA]] {
            assert_eq!(cards(makers).note, None, "{makers:X?}");
        }
        assert_eq!(vulkan(Err("x".into())).note, None);
    }

    /// Every check answers on this PC, whatever it finds, and none hangs.
    #[test]
    fn they_all_answer() {
        for c in all(Path::new(r"C:\nowhere")) {
            println!("{}: {:?} {} {}", c.name, c.ok, c.says, c.note.unwrap_or_default());
            assert!(!c.says.is_empty() && !c.fix.is_empty());
        }
    }
}
