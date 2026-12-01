#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Tests for openvr_paths.py and launch-steamvr.sh --restore, on made-up files: python3 tools/test_openvr_paths.py"""

import json
import os
import stat
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import openvr_paths as vr  # noqa: E402

SONY = "/steam/PlayStation VR2 App/SteamVR_Plug-In"


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.home = self.tmp.name
        self.env = {"HOME": self.home}
        self.steamvr = self.put_steamvr("Steam/steamapps/common/SteamVR")
        self.plugin = self.home + "/build/" + vr.OURS
        self.path = vr.vrpath_file(self.env)
        self.state = self.path + ".psvr2-driverkit-session"
        os.makedirs(os.path.dirname(self.path))

    def tearDown(self):
        self.tmp.cleanup()

    def put_steamvr(self, at):
        d = os.path.join(self.home, at)
        os.makedirs(d + "/bin/linux64", exist_ok=True)
        for f in ("bin/vrstartup.sh", "bin/linux64/vrclient.so"):
            open(os.path.join(d, f), "w").close()
        return d

    def put(self, drivers, runtime=None, **more):
        data = {"external_drivers": drivers, "runtime": [self.steamvr] if runtime is None else runtime, "config": ["/c"]}
        vr.save(self.path, {**data, **more})

    def now(self):
        return vr.load(self.path)

    def start(self):
        return vr.start(self.path, self.plugin, self.steamvr, self.state)

    def end(self):
        return vr.end(self.path, self.state)


class OpenXr(Case):
    def setUp(self):
        super().setUp()
        self.manifest = self.steamvr + "/steamxr_linux64.json"
        vr.save(self.manifest, {"runtime": {"VALVE_runtime_is_steamvr": True, "library_path": "bin/linux64/vrclient.so"}})
        self.x64, self.plain = vr.openxr_files(self.env)
        os.makedirs(os.path.dirname(self.plain))

    def other(self, path):
        open(self.home + "/other.so", "w").close()
        vr.save(path, {"runtime": {"name": "Other", "library_path": self.home + "/other.so"}})

    def begin(self):
        return vr.start_openxr(self.env, self.steamvr)

    def test_unset_or_gone_is_set_and_stays(self):
        os.rmdir(os.path.dirname(self.plain))
        for gone in (False, True):
            if gone:
                os.unlink(self.plain)
                os.symlink("/gone.json", self.plain)
            self.assertTrue(self.begin())
            self.assertEqual(os.readlink(self.plain), self.manifest)
            self.assertEqual(vr.end_openxr(self.env), [])
            self.assertEqual(vr.check_openxr(self.env, self.steamvr)[0], "ok")
            self.assertEqual(self.begin(), [])

    def test_another_runtime_comes_back(self):
        for path in (self.plain, self.x64):
            self.other(path)
            before = open(path).read()
            self.begin()
            self.assertEqual(vr.check_openxr(self.env, self.steamvr)[0], "ok")
            self.begin()  # killed, started again
            vr.end_openxr(self.env)
            self.assertEqual(open(path).read(), before)
            self.assertFalse(os.path.lexists(path + vr.KEPT))

    def test_layers_and_variables_are_named(self):
        env = {**self.env, "XDG_CONFIG_DIRS": self.home + "/xdg", "XDG_DATA_DIRS": self.home + "/data"}
        self.put([])
        levels = lambda steam: [t for _, t in vr.check(env, self.steamvr, steam)]
        self.assertFalse([t for t in levels({}) if "OpenXR layer" in t])
        d = self.home + "/.local/share/openxr/1/api_layers/implicit.d"
        os.makedirs(d)
        vr.save(d + "/a.json", {"api_layer": {"name": "XR_APILAYER_a"}})
        with open(d + "/b.json", "w", encoding="utf-8") as f:
            f.write("{")
        said = [t for t in levels({}) if "OpenXR layer" in t]
        self.assertEqual(len(said), 2)
        self.assertIn("XR_APILAYER_a", said[0])
        self.assertTrue([t for t in levels({"XR_ENABLE_API_LAYERS": "x"}) if "XR_ENABLE_API_LAYERS=x" in t])

    def test_a_runtime_set_meanwhile_stays(self):
        self.other(self.plain)
        self.begin()
        os.unlink(self.plain)
        os.symlink(self.home + "/new.json", self.plain)
        vr.end_openxr(self.env)
        self.assertEqual(os.readlink(self.plain), self.home + "/new.json")
        self.assertFalse(os.path.lexists(self.plain + vr.KEPT))


class Files(Case):
    def test_where_steamvr_looks(self):
        self.assertEqual(vr.vrpath_file({"HOME": "/h"}), "/h/.config/openvr/openvrpaths.vrpath")
        self.assertEqual(vr.vrpath_file({"HOME": "/h", "XDG_CONFIG_HOME": ""}), "/h/.config/openvr/openvrpaths.vrpath")
        self.assertEqual(vr.vrpath_file({"HOME": "/h", "XDG_CONFIG_HOME": "/x"}), "/x/openvr/openvrpaths.vrpath")
        self.assertEqual(vr.vrpath_file({"HOME": "/h", "XDG_CONFIG_HOME": "/x", "VR_PATHREG_OVERRIDE": "/o"}), "/o")

    def test_replaced_in_one_step_through_a_symlink(self):
        real = self.home + "/dotfiles-v"
        vr.write(real, "{}")
        os.chmod(real, 0o600)
        os.symlink(real, self.path)
        self.put(["/a"])
        self.assertTrue(os.path.islink(self.path))
        self.assertEqual(stat.S_IMODE(os.stat(real).st_mode), 0o600)
        self.assertEqual([f for f in os.listdir(self.home) if f.startswith(".psvr2-")], [])

    def test_a_broken_file_is_reported_and_kept(self):
        for text in ('{"external_drivers": [', "[]", ""):
            with open(self.path, "w") as f:
                f.write(text)
            with self.assertRaises(vr.Broken):
                self.start()
            with open(self.path) as f:
                self.assertEqual(f.read(), text)
            self.assertFalse(os.path.exists(self.state))

    def test_odd_types_dont_break_it(self):
        self.put("not a list", runtime=None)
        vr.save(self.path, {"external_drivers": "x", "runtime": {"a": 1}})
        self.start()
        self.assertEqual(self.now()["external_drivers"], [self.plugin])
        self.assertEqual(self.now()["runtime"], [self.steamvr])


class Session(Case):
    def test_start_and_end(self):
        self.put([SONY, "/slimevr"], version=1)
        self.start()
        self.assertEqual(self.now()["external_drivers"], [self.plugin])
        self.end()
        self.assertEqual(self.now(), {"external_drivers": [SONY, "/slimevr"], "runtime": [self.steamvr], "config": ["/c"], "version": 1})
        self.assertFalse(os.path.exists(self.state))

    def test_games_get_steamvr_for_the_session_only(self):
        self.put([], runtime=["/other/runtime"])
        self.start()
        self.assertEqual(self.now()["runtime"], [self.steamvr, "/other/runtime"])
        self.end()
        self.assertEqual(self.now()["runtime"], ["/other/runtime"])

    def test_the_same_steamvr_by_another_name_is_left(self):
        link = self.home + "/link"
        os.symlink(self.steamvr, link)
        self.put([], runtime=[link, "/b"])
        self.start()
        self.assertEqual(self.now()["runtime"], [link, "/b"])

    def test_what_others_changed_stays(self):
        self.put(["/a"])
        self.start()
        self.put([self.plugin, "/slimevr"], runtime=["/new/SteamVR"], log=["/l"])
        self.end()
        self.assertEqual(self.now()["external_drivers"], ["/a", "/slimevr"])
        self.assertEqual(self.now()["runtime"], ["/new/SteamVR"])
        self.assertEqual(self.now()["log"], ["/l"])

    def test_killed_then_registered_at_a_new_place(self):
        old, new = "/old/" + vr.OURS, "/new/" + vr.OURS
        self.put([old, "/slimevr"])
        self.start()
        self.put([new])
        self.end()
        self.assertEqual(self.now()["external_drivers"], ["/slimevr", new])

    def test_unregistered_meanwhile_stays_unregistered(self):
        self.put([self.plugin, "/slimevr"])
        self.start()
        self.put([])
        self.end()
        self.assertEqual(self.now()["external_drivers"], ["/slimevr"])

    def test_killed_then_started_again(self):
        self.put([SONY])
        self.start()
        self.start()
        self.assertEqual(self.now()["external_drivers"], [self.plugin])
        self.end()
        self.assertEqual(self.now()["external_drivers"], [SONY])

    def test_killed_between_the_record_and_the_change(self):
        for drivers in ([], [SONY], [self.plugin], ["/slimevr", self.plugin]):
            self.put(drivers)
            vr.save(self.state, {"drivers": drivers, "runtime": ["/r"], "our_drivers": [self.plugin], "our_runtime": ["/r2"]})
            self.end()
            self.assertEqual(sorted(self.now()["external_drivers"]), sorted(drivers))
            self.assertEqual(self.now()["runtime"], [self.steamvr])

    def test_a_broken_record_changes_nothing(self):
        self.put([self.plugin])
        vr.write(self.state, "{")
        self.end()
        self.assertEqual(self.now()["external_drivers"], [self.plugin])
        self.assertFalse(os.path.exists(self.state))

    def test_the_file_gone_at_the_end(self):
        self.put([SONY])
        self.start()
        os.unlink(self.path)
        self.assertIn("not restored", self.end()[0])
        self.assertTrue(os.path.exists(self.state))


class OldBackup(Case):
    def test_drivers_come_back_the_rest_stays(self):
        backup = self.path + ".psvr2-test-backup"
        self.put([SONY], runtime=["/old"])
        os.rename(self.path, backup)
        self.put([self.plugin], runtime=["/new"])
        vr.end_old(self.path, backup)
        self.assertEqual(self.now()["external_drivers"], [SONY])
        self.assertEqual(self.now()["runtime"], ["/new"])
        self.assertFalse(os.path.exists(backup))

    def test_registered_at_a_new_place_since(self):
        backup = self.path + ".psvr2-test-backup"
        self.put(["/old/" + vr.OURS, "/slimevr"])
        os.rename(self.path, backup)
        self.put([self.plugin])
        vr.end_old(self.path, backup)
        self.assertEqual(self.now()["external_drivers"], ["/slimevr", self.plugin])


class Finding(Case):
    def steam(self, at, *libs):
        root = os.path.join(self.home, at)
        os.makedirs(root + "/steamapps", exist_ok=True)
        with open(root + "/steamapps/libraryfolders.vdf", "w") as f:
            for i, lib in enumerate(libs):
                f.write(f'"{i}"\n{{\n\t"path"\t\t"{lib}"\n}}\n')
        return root

    def test_in_another_library_of_every_kind_of_install(self):
        want = self.put_steamvr("disk two/steamapps/common/SteamVR")
        for at in (".local/share/Steam", ".steam/debian-installation", ".var/app/com.valvesoftware.Steam/.local/share/Steam", "snap/steam/common/.local/share/Steam"):
            root = self.steam(at, self.home + "/disk two")
            self.assertEqual(vr.find_steamvr(self.env), want, at)
            os.unlink(root + "/steamapps/libraryfolders.vdf")
        self.assertIsNone(vr.find_steamvr(self.env))

    def test_the_registered_one_first_but_only_if_its_steamvr(self):
        lib = self.put_steamvr(".local/share/Steam/steamapps/common/SteamVR")
        self.put([])
        self.assertEqual(vr.find_steamvr(self.env), self.steamvr)
        self.put([], runtime=["/gone", self.home])
        self.assertEqual(vr.find_steamvr(self.env), lib)

    def test_settings_come_first(self):
        mine = self.put_steamvr("mine")
        self.put([])
        self.assertEqual(vr.find_steamvr({**self.env, "STEAMVR_DIR": mine}), mine)
        self.assertIsNone(vr.find_steamvr({**self.env, "STEAMVR_DIR": self.home + "/no"}))
        root = self.steam("elsewhere", self.home + "/two")
        two = self.put_steamvr("two/steamapps/common/SteamVR")
        self.assertEqual(vr.find_steamvr({**self.env, "STEAM_ROOT": root}), two)

    def test_folders(self):
        self.assertIsNone(vr.folder(self.env, "config"))
        self.put([])
        self.assertEqual(vr.folder(self.env, "config"), "/c")
        self.assertIsNone(vr.folder(self.env, "log"))


class Check(Case):
    def setUp(self):
        super().setUp()
        self.env["XDG_CONFIG_DIRS"] = self.home + "/etc/xdg"  # not this system's
        self.put([])

    def openxr(self, text, at=None, name="active_runtime.json"):
        d = at or self.home + "/.config/openxr/1"
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name), "w") as f:
            f.write(text if isinstance(text, str) else json.dumps(text))

    def steamvr_manifest(self, steamvr):
        with open(steamvr + "/steamxr_linux64.json", "w") as f:
            json.dump({"runtime": {"name": "SteamVR", "VALVE_runtime_is_steamvr": True, "library_path": "bin/linux64/vrclient.so"}}, f)
        return steamvr + "/steamxr_linux64.json"

    def link(self, target):
        os.makedirs(self.home + "/.config/openxr/1", exist_ok=True)
        at = self.home + "/.config/openxr/1/active_runtime.json"
        if os.path.lexists(at):
            os.unlink(at)
        os.symlink(target, at)

    def xr(self):
        return vr.check_openxr(self.env, self.steamvr)

    def test_openxr_steamvr_by_symlink_as_it_makes_it(self):
        self.link(self.steamvr_manifest(self.steamvr))
        self.assertEqual(self.xr()[0], "ok")

    def test_openxr_the_systems_when_the_user_has_none(self):
        m = json.load(open(self.steamvr_manifest(self.steamvr)))
        m["runtime"]["library_path"] = self.steamvr + "/bin/linux64/vrclient.so"
        self.openxr(m, at=self.home + "/etc/xdg/openxr/1")
        self.assertEqual(self.xr()[0], "ok")

    def test_openxr_the_one_for_this_machine_first(self):
        self.link(self.steamvr_manifest(self.steamvr))
        self.openxr({"runtime": {"name": "Monado", "library_path": "libopenxr_monado.so"}}, name="active_runtime.x86_64.json")
        self.assertIn("Monado", self.xr()[1])

    def test_openxr_faults(self):
        other = self.put_steamvr("other/SteamVR")
        for setup, word in (
            (lambda: self.link("/gone/steamxr_linux64.json"), "which is gone"),
            (lambda: self.link(self.steamvr_manifest(other)), "another SteamVR"),
        ):
            setup()
            self.assertEqual(self.xr()[0], "??")
            self.assertIn(word, self.xr()[1])
        os.unlink(self.home + "/.config/openxr/1/active_runtime.json")
        for text, word in (
            ("{", "valid JSON"),
            ({}, "names no library"),
            ({"runtime": {"library_path": "./gone.so"}}, "which is gone"),
            ({"runtime": {"name": "Monado", "library_path": "libopenxr_monado.so"}}, "get Monado"),
        ):
            self.openxr(text)
            self.assertEqual(self.xr()[0], "??")
            self.assertIn(word, self.xr()[1])

    def test_openxr_none(self):
        if os.path.lexists("/etc/openxr/1/active_runtime.json") or os.path.lexists("/etc/openxr/1/active_runtime.x86_64.json"):
            self.skipTest("this system sets one in /etc")
        self.assertIn("no OpenXR runtime", self.xr()[1])

    def levels(self, steam=None):
        return vr.check(self.env, self.steamvr, steam or {})

    def test_openvr(self):
        self.assertEqual(self.levels()[0][0], "ok")
        self.put([], runtime=["/some/xrizer"])
        self.assertIn("/some/xrizer (gone)", self.levels()[0][1])
        self.put([], runtime=[])
        self.assertIn("nothing", self.levels()[0][1])
        vr.write(self.path, "{")
        self.assertEqual([x[0] for x in self.levels()], ["!!"])

    @unittest.skipIf(os.geteuid() == 0, "root can write anywhere")
    def test_a_read_only_folder_is_said(self):
        d = os.path.dirname(self.path)
        os.chmod(d, 0o500)
        try:
            self.assertIn("!!", [x[0] for x in self.levels()])
        finally:
            os.chmod(d, 0o700)

    def said(self, steam):
        return [t for _, t in vr.variable_problems(self.env, steam, self.steamvr)]

    def test_variables(self):
        self.assertEqual(self.said({}), [])
        self.assertEqual(len(self.said({"VR_OVERRIDE": "/xrizer"})), 1)
        self.assertEqual(self.said({"VR_OVERRIDE": self.steamvr}), [])
        self.assertEqual(len(self.said({"XR_RUNTIME_JSON": "/monado.json"})), 1)
        self.assertEqual(self.said({"XR_RUNTIME_JSON": self.steamvr_manifest(self.steamvr)}), [])
        self.assertEqual(len(self.said({"VR_PATHREG_OVERRIDE": "/elsewhere"})), 1)
        self.assertEqual(len(self.said({"XDG_CONFIG_HOME": "/elsewhere"})), 1)
        self.assertEqual(self.said({"XDG_CONFIG_HOME": self.home + "/.config"}), [])
        self.env["VR_OVERRIDE"] = "/xrizer"
        self.assertIn("this shell", self.said({})[0])

    def test_steams_variables_are_read_and_only_these(self):
        for pid, comm, environ in (
            ("1", "init", b"VR_OVERRIDE=/no\0"),
            ("77", "steam", b"SECRET=x\0VR_OVERRIDE=/xrizer\0XDG_CONFIG_HOME=/x=y\0"),
        ):
            os.makedirs(f"{self.home}/proc/{pid}")
            with open(f"{self.home}/proc/{pid}/comm", "w") as f:
                f.write(comm + "\n")
            with open(f"{self.home}/proc/{pid}/environ", "wb") as f:
                f.write(environ)
        self.assertEqual(vr.steam_environ(self.home + "/proc"), {"VR_OVERRIDE": "/xrizer", "XDG_CONFIG_HOME": "/x=y"})
        self.assertEqual(vr.steam_environ(self.home + "/none"), {})


class Launcher(Case):
    """launch-steamvr.sh itself; --restore starts nothing."""

    def restore(self, **env):
        r = subprocess.run(
            ["bash", os.path.join(HERE, "..", "launch-steamvr.sh"), "--restore"],
            env={"PATH": os.environ["PATH"], "HOME": self.home, **env},
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout

    def test_restore_after_a_kill(self):
        self.put([SONY, "/slimevr"])
        self.start()
        self.assertIn("Restored", self.restore())
        self.assertEqual(self.now()["external_drivers"], [SONY, "/slimevr"])

    def test_restore_in_xdg_config_home(self):
        xdg = self.home + "/x dg"
        os.makedirs(xdg + "/openvr")
        self.path = vr.vrpath_file({"XDG_CONFIG_HOME": xdg})
        self.state = self.path + ".psvr2-driverkit-session"
        self.put([SONY])
        self.start()
        self.restore(XDG_CONFIG_HOME=xdg)
        self.assertEqual(self.now()["external_drivers"], [SONY])

    def test_restore_an_older_launchers_backup(self):
        self.put([SONY])
        os.rename(self.path, self.path + ".psvr2-test-backup")
        self.put([self.plugin])
        self.restore()
        self.assertEqual(self.now()["external_drivers"], [SONY])

    def test_nothing_to_restore(self):
        self.put([SONY])
        self.assertEqual(self.restore().strip(), "")
        self.assertEqual(self.now()["external_drivers"], [SONY])

    def test_no_file_at_all(self):
        self.assertEqual(self.restore().strip(), "")


if __name__ == "__main__":
    unittest.main()
