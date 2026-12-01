"""Host tests for h713-files: a fake sysfs with one USB drive, stand-in mount, umount and systemctl, a fixture tree for the drive's
files. The program runs with --test: keys as lines on stdin, "dump" prints the list, "snap FILE" the canvas.

python3 -m unittest discover -s tests -v   (from userspace/h713-files, after `make host`)
"""

import os
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, "..", "h713-files")
FONTS = [os.environ.get("H713_TEST_FONT", ""), "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"]
GROUND = (0x0b, 0x0e, 0x0d)

MOUNT = """#!/bin/sh
echo "mount $*" >> "$T/log"
fs= opts= 
while [ $# -gt 2 ]; do case $1 in -t) fs=$2; shift 2;; -o) opts=$2; shift 2;; *) shift;; esac; done
case "$opts" in *iocharset=utf8*) [ -n "$FAIL_UTF8" ] && exit 32;; esac
dev=$1; dir=$2
rmdir "$dir" && ln -s "$T/fixture/$(basename "$dev")" "$dir"
"""
UMOUNT = """#!/bin/sh
echo "umount $*" >> "$T/log"
for a in "$@"; do [ "$a" = -l ] || t=$a; done
rm -f "$t"
"""
SYSTEMCTL = """#!/bin/sh
echo "systemctl $*" >> "$T/log"
cp "$H713_FILES_RUN/play.m3u" "$T/played.m3u"; cp "$H713_FILES_RUN/start" "$T/played.start"
code=$(cat "$T/exit-code" 2>/dev/null || echo 0)
[ "$code" = none ] || echo "$code" > "$H713_FILES_RUN/last-exit"
exit 0
"""


def font():
    return next((f for f in FONTS if f and os.path.exists(f)), "")


class Files(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.mkdtemp(prefix="h713-files-test-")
        t = self.t
        self.addCleanup(shutil.rmtree, t, True)
        real = os.path.join(t, "sys/devices/pci0/usb1/1-1/block/sda")
        os.makedirs(os.path.join(real, "sda1"))
        open(os.path.join(real, "sda1/size"), "w").write("15625000\n")      # 8.0 GB
        open(os.path.join(real, "sda1/partition"), "w").write("1\n")
        open(os.path.join(real, "size"), "w").write("15626000\n")
        os.makedirs(os.path.join(t, "sys/class/block"))
        os.symlink(real, os.path.join(t, "sys/class/block/sda"))
        os.symlink(os.path.join(real, "sda1"), os.path.join(t, "sys/class/block/sda1"))
        emmc = os.path.join(t, "sys/devices/platform/mmc/block/mmcblk0/mmcblk0p1")
        os.makedirs(emmc)
        open(os.path.join(emmc, "size"), "w").write("99999999\n")
        os.symlink(emmc, os.path.join(t, "sys/class/block/mmcblk0p1"))
        os.makedirs(os.path.join(t, "dev/disk/by-label"))
        open(os.path.join(t, "dev/sda1"), "w").close()
        os.symlink("../../sda1", os.path.join(t, "dev/disk/by-label/MOVIES"))
        os.makedirs(os.path.join(t, "proc"))
        self.fs("nodev\tsysfs\n\tvfat\n\text4\n")
        fx = os.path.join(t, "fixture/sda1")
        for p in ("Movies/Ep 10.mkv", "Movies/Ep 2.mkv", "Movies/a.mp3", "Movies/notes.txt", "Music/song.flac", "readme.txt",
                  ".hidden/x.mkv", "Movies/.trash.mkv", "Pic.jpg", "Intro.MP4"):
            os.makedirs(os.path.dirname(os.path.join(fx, p)), exist_ok=True)
            open(os.path.join(fx, p), "w").close()
        os.makedirs(os.path.join(t, "bin"))
        for name, body in (("mount", MOUNT), ("umount", UMOUNT), ("systemctl", SYSTEMCTL)):
            p = os.path.join(t, "bin", name)
            open(p, "w").write(body)
            os.chmod(p, 0o755)
        open(os.path.join(t, "log"), "w").close()

    def fs(self, text):
        open(os.path.join(self.t, "proc/filesystems"), "w").write(text)

    def env(self, **extra):
        t = self.t
        e = dict(os.environ, T=t, H713_FILES_SYS=os.path.join(t, "sys"), H713_FILES_DEV=os.path.join(t, "dev"),
                 H713_FILES_PROC=os.path.join(t, "proc"), H713_FILES_RUN=os.path.join(t, "run"),
                 H713_FILES_MOUNT=os.path.join(t, "bin/mount"), H713_FILES_UMOUNT=os.path.join(t, "bin/umount"),
                 H713_FILES_SYSTEMCTL=os.path.join(t, "bin/systemctl"), H713_FILES_ENDED=os.path.join(t, "ended"),
                 H713_SETTINGS_ETC=os.path.join(t, "etc"), H713_FILES_FONT=font(), H713_FILES_NO_AUTO="1")
        e.update(extra)
        return e

    def run_keys(self, keys, size="1280x720", **env):
        """The page with these lines on stdin; returns (exit status, stdout, the program's stderr)."""
        p = subprocess.run([BIN, "--test", "--size", size], input="\n".join(keys) + "\n", capture_output=True, text=True,
                           env=self.env(**env), timeout=20)
        return p.returncode, p.stdout, p.stderr

    def dumps(self, out):
        return [d.strip().splitlines() for d in out.split("--\n") if d.strip()]

    @staticmethod
    def names(lines):
        import re
        return [re.match(r"(?:> )?(?:dev|dir|file) (.*)", x.strip()).group(1) for x in lines]

    def log(self):
        return open(os.path.join(self.t, "log")).read()

    # ---------------------------------------------------------------------------------------------------------------

    def test_lists_only_the_usb_drive(self):
        rc, out, _ = self.run_keys(["dump", "back"])
        self.assertEqual(rc, 0)
        d = self.dumps(out)[0]
        self.assertIn("depth 1", d[0])
        self.assertEqual(len(d), 2, d)
        self.assertRegex(d[1], r"> dev MOVIES\s+\W+\s+8\.0 GB")

    def test_open_mounts_read_only_and_lists_media(self):
        rc, out, _ = self.run_keys(["ok", "dump", "back"])
        d = self.dumps(out)[0]
        self.assertIn('depth 2 head "MOVIES"', d[0])
        names = self.names(d[1:])
        self.assertEqual(names, ["Movies", "Music", "Intro.MP4"])         # folders first, no readme, no picture, nothing hidden
        mount = [l for l in self.log().splitlines() if l.startswith("mount")][0]
        for want in ("-t vfat", "ro,", "nosuid", "nodev", "noexec", "iocharset=utf8"):
            self.assertIn(want, mount)
        self.assertEqual(rc, 0)

    def test_natural_order_and_back_keeps_the_place(self):
        rc, out, _ = self.run_keys(["ok", "ok", "dump", "back", "dump", "back", "dump", "back"])
        d = self.dumps(out)
        names = self.names(d[0][1:])
        self.assertEqual(names, ["a.mp3", "Ep 2.mkv", "Ep 10.mkv"])
        self.assertIn('depth 2 head "MOVIES" sel 0', d[1][0])
        self.assertIn("> dir Movies", "\n".join(d[1]))
        self.assertIn("depth 1", d[2][0])
        self.assertEqual(rc, 0)

    def test_head_shows_the_folders(self):
        _, out, _ = self.run_keys(["ok", "ok", "dump", "back", "back", "back"])
        self.assertIn('head "MOVIES / Movies"', self.dumps(out)[0][0])

    def test_play_hands_the_folder_to_the_player_and_comes_back(self):
        rc, out, _ = self.run_keys(["ok", "ok", "down", "down", "ok", "dump", "back", "back", "back"])
        self.assertIn("systemctl start --wait h713-player.service", self.log())
        lines = open(os.path.join(self.t, "played.m3u")).read().splitlines()
        self.assertEqual([os.path.basename(x) for x in lines], ["a.mp3", "Ep 2.mkv", "Ep 10.mkv"])
        self.assertTrue(all(x.startswith(os.path.join(self.t, "run/mnt/sda1/Movies/")) for x in lines))
        self.assertEqual(open(os.path.join(self.t, "played.start")).read().strip(), "2")
        d = self.dumps(out)[0]
        self.assertIn("> file Ep 10.mkv", "\n".join(d))                  # the page is back on the same file
        self.assertTrue(os.path.exists(os.path.join(self.t, "ended")))   # h713-keys must not open the launcher for this end
        self.assertEqual(rc, 0)

    def test_player_that_cannot_play_says_so(self):
        open(os.path.join(self.t, "exit-code"), "w").write("2\n")
        rc, out, _ = self.run_keys(["ok", "ok", "ok", "dump", "back", "back", "back"])
        self.assertEqual(rc, 0)
        self.assertIn('note "Cannot play a.mp3"', self.dumps(out)[0][0])

    def test_mpv_status_1_and_3_say_what_they_mean(self):
        for code, text in (("1", "The player could not start"), ("3", "Some of the files could not be played")):
            open(os.path.join(self.t, "exit-code"), "w").write(code + "\n")
            rc, out, _ = self.run_keys(["ok", "ok", "ok", "dump", "back", "back", "back"])
            self.assertEqual(rc, 0)
            self.assertIn('note "%s"' % text, self.dumps(out)[0][0])

    def test_home_in_the_player_is_what_home_is_on_the_page(self):
        open(os.path.join(self.t, "exit-code"), "w").write("8\n")
        rc, out, _ = self.run_keys(["ok", "ok", "ok", "dump"])
        self.assertEqual(rc, 10)                                          # the mode below, as Home on the page
        self.assertEqual(self.dumps(out), [])                             # no page after it
        self.assertTrue(os.path.exists(os.path.join(self.t, "ended")))
        os.makedirs(os.path.join(self.t, "etc"), exist_ok=True)
        with open(os.path.join(self.t, "etc", "keys.conf"), "w") as f:
            f.write("page_exit = launcher\n")
        rc, out, _ = self.run_keys(["ok", "ok", "ok", "dump"])
        self.assertEqual(rc, 0)                                           # the launcher, with page_exit = launcher
        self.assertEqual(self.dumps(out), [])

    def test_a_player_stopped_from_outside_leaves_the_drive_mounted_for_the_one_the_wake_starts(self):
        open(os.path.join(self.t, "exit-code"), "w").write("none\n")
        rc, _, _ = self.run_keys(["ok", "ok", "ok"])
        self.assertEqual(rc, 10)
        self.assertNotIn("umount", self.log())                               # h713-sleep-post starts the player on the playlist again
        self.assertTrue(os.path.exists(os.path.join(self.t, "run/mnt/sda1")))

    def test_names_with_a_line_break_are_not_listed_and_the_playlist_stays_in_step(self):
        movies = os.path.join(self.t, "fixture/sda1/Movies")
        open(os.path.join(movies, "b\nad.mkv"), "w").close()
        os.makedirs(os.path.join(self.t, "fixture/sda1/Odd\nFolder"))
        open(os.path.join(self.t, "fixture/sda1/Odd\nFolder/x.mkv"), "w").close()
        _, out, _ = self.run_keys(["ok", "dump", "ok", "dump", "down", "down", "ok", "back", "back", "back"])
        d = self.dumps(out)
        self.assertNotIn("Odd", "\n".join(d[0]))                             # the drive's top level: no folder with a line break
        self.assertIn("Movies", "\n".join(d[0]))
        self.assertNotIn("ad.mkv", "\n".join(d[1]))                          # inside Movies: no file with one
        lines = open(os.path.join(self.t, "played.m3u")).read().splitlines()
        self.assertEqual([os.path.basename(x) for x in lines], ["a.mp3", "Ep 2.mkv", "Ep 10.mkv"])
        self.assertEqual(open(os.path.join(self.t, "played.start")).read().strip(), "2")    # the file that was chosen

    @unittest.skipUnless(font(), "no font (set H713_TEST_FONT)")
    def test_the_position_counter_in_the_header_follows_the_selection(self):
        big = os.path.join(self.t, "fixture/sda1/Big")
        os.makedirs(big)
        for i in range(30):
            open(os.path.join(big, "f%02d.mkv" % i), "w").close()
        a, b = os.path.join(self.t, "a.pam"), os.path.join(self.t, "b.pam")
        self.run_keys(["ok", "ok", "snap " + a, "down", "snap " + b, "back", "back", "back"])

        def header(path):
            data = open(path, "rb").read()
            px = data[data.index(b"ENDHDR\n") + 7:]
            return px[:110 * 1280 * 4]                                       # the header only: the first row starts at y = 129

        self.assertNotEqual(header(a), header(b))                            # "1 / 30" became "2 / 30"

    def test_player_run_done_hands_over_only_a_number_and_never_follows_a_link(self):
        """ExecStopPost runs as root over a directory of the player user: it must not copy what is in there."""
        script = os.path.join(HERE, "../../../rootfs/overlay-files/usr/local/sbin/h713-player-run")
        own, run = os.path.join(self.t, "own"), os.path.join(self.t, "runfiles")
        os.makedirs(own)
        os.makedirs(run)
        secret = os.path.join(self.t, "secret")
        open(secret, "w").write("root-only\n")

        def done():
            subprocess.run(["sh", script, "done"], env=dict(os.environ, RUNTIME_DIRECTORY=own, H713_FILES_RUN=run), check=True)
            last = os.path.join(run, "last-exit")
            return open(last).read() if os.path.exists(last) else None

        self.assertIsNone(done())                                          # no file: stopped from outside
        open(os.path.join(own, "exit"), "w").write("2\n")
        self.assertEqual(done(), "2\n")                                    # a number is handed over
        os.unlink(os.path.join(run, "last-exit"))
        open(os.path.join(own, "exit"), "w").write("3 and a very long line of whatever mpv could be made to write")
        self.assertEqual(done(), "3\n")                                    # four characters at most, digits only
        os.unlink(os.path.join(run, "last-exit"))
        os.unlink(os.path.join(own, "exit"))
        os.symlink(secret, os.path.join(own, "exit"))
        self.assertIsNone(done())                                          # a link is not followed
        os.unlink(os.path.join(own, "exit"))
        open(os.path.join(own, "exit"), "w").write("none of it is a number")
        self.assertIsNone(done())                                          # no digits, no last-exit

    def test_scrolling_shows_the_new_rows(self):
        """A scroll redraws the whole canvas: it has to be shown too (a snapshot is taken at every show)."""
        big = os.path.join(self.t, "fixture/sda1/Big")
        os.makedirs(big)
        for i in range(30):
            open(os.path.join(big, "f%02d.mkv" % i), "w").close()

        def shown(keys):
            snaps = os.path.join(self.t, "snaps%d" % len(keys))
            os.makedirs(snaps)
            self.run_keys(keys + ["back", "back", "back"], H713_FILES_SNAP=snaps)
            return len(os.listdir(snaps))

        self.assertGreater(shown(["ok", "ok", "up"]), shown(["ok", "ok"]))    # Up from the first row wraps and scrolls

    def test_a_stick_swapped_for_another_is_not_the_old_mount(self):
        import time
        real = os.path.join(self.t, "sys/devices/pci0/usb1/1-1/block/sda")
        open(os.path.join(real, "diskseq"), "w").write("11\n")
        p = subprocess.Popen([BIN, "--test", "--size", "1280x720"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=self.env())
        p.stdin.write("ok\nok\n")
        p.stdin.flush()
        time.sleep(0.3)
        open(os.path.join(real, "diskseq"), "w").write("12\n")             # another stick, the same name sda1
        p.stdin.write("rescan\ndump\nback\n")
        p.stdin.flush()
        out, _ = p.communicate(timeout=10)
        d = self.dumps(out)[0]
        self.assertIn("depth 1", d[0])                                     # back at the drives, not inside the old stick
        self.assertIn('note "The drive was removed"', d[0])
        self.assertIn("umount -l", self.log())                             # the old mount is let go

    def test_a_label_that_comes_after_the_drive_is_not_a_removed_drive(self):
        import time
        label = os.path.join(self.t, "dev/disk/by-label/MOVIES")
        os.unlink(label)                                                   # udev has not made the link yet
        p = subprocess.Popen([BIN, "--test", "--size", "1280x720"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=self.env())
        p.stdin.write("ok\nok\n")
        p.stdin.flush()
        time.sleep(0.3)
        os.symlink("../../sda1", label)                                    # the label arrives, the stick is the same
        p.stdin.write("rescan\ndump\nback\n")
        p.stdin.flush()
        out, _ = p.communicate(timeout=10)
        d = self.dumps(out)[0]
        self.assertNotIn("depth 1", d[0])                                  # still inside the stick, not back at the drives
        self.assertNotIn("The drive was removed", d[0])

    def test_player_stopped_from_outside_leaves_the_wall_to_the_mode(self):
        open(os.path.join(self.t, "exit-code"), "w").write("none\n")
        rc, out, _ = self.run_keys(["ok", "ok", "ok", "dump"])
        self.assertEqual(rc, 10)
        self.assertEqual(self.dumps(out), [])                             # no page after it

    def test_home_and_power_end_with_the_launchers_numbers(self):
        self.assertEqual(self.run_keys(["home"])[0], 10)                  # Home: everything closes, the mode is on the wall
        self.assertEqual(self.run_keys(["power"])[0], 11)
        self.assertEqual(self.run_keys(["ok", "launcher"])[0], 0)

    def test_page_exit_launcher_makes_home_open_the_launcher(self):
        os.makedirs(os.path.join(self.t, "etc"), exist_ok=True)
        with open(os.path.join(self.t, "etc", "keys.conf"), "w") as f:
            f.write("page_exit = launcher\n")
        self.assertEqual(self.run_keys(["home"])[0], 0)
        self.assertEqual(self.run_keys(["power"])[0], 11)

    def test_utf8_charset_missing_is_tried_again_without(self):
        rc, out, _ = self.run_keys(["ok", "dump", "back"], FAIL_UTF8="1")
        mounts = [l for l in self.log().splitlines() if l.startswith("mount")]
        self.assertEqual(len(mounts), 2)
        self.assertIn("iocharset=utf8", mounts[0])
        self.assertNotIn("iocharset", mounts[1])
        self.assertIn("depth 2", self.dumps(out)[0][0])

    def test_unsupported_file_system_is_said(self):
        self.fs("nodev\tsysfs\n\tvfat_not\n")
        _, out, _ = self.run_keys(["ok", "dump", "back"])
        d = self.dumps(out)[0]
        self.assertIn("depth 1", d[0])
        self.assertIn('note "Cannot read MOVIES', d[0])

    def test_exfat_is_used_when_the_kernel_has_it(self):
        self.fs("nodev\tsysfs\n\texfat\n\tvfat\n")
        self.run_keys(["ok", "back"])
        self.assertIn("-t vfat", self.log())                              # vfat first; exfat only when vfat is not there
        self.fs("nodev\tsysfs\n\texfat\n")
        open(os.path.join(self.t, "log"), "w").close()
        self.run_keys(["ok", "back"])
        self.assertIn("-t exfat", self.log())

    def test_unplug_while_inside(self):
        import threading
        import time
        p = subprocess.Popen([BIN, "--test", "--size", "1280x720"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=self.env())
        p.stdin.write("ok\nok\n")
        p.stdin.flush()
        time.sleep(0.3)
        os.unlink(os.path.join(self.t, "sys/class/block/sda1"))
        os.unlink(os.path.join(self.t, "sys/class/block/sda"))
        p.stdin.write("rescan\ndump\nback\n")
        p.stdin.flush()
        out, _ = p.communicate(timeout=10)
        d = self.dumps(out)[0]
        self.assertIn("depth 1", d[0])
        self.assertIn('note "The drive was removed"', d[0])
        self.assertEqual(len(d), 1)                                        # no drive left
        self.assertIn("umount -l", self.log())

    def test_everything_mounted_is_unmounted_at_the_end(self):
        self.run_keys(["ok", "back", "back"])
        self.assertRegex(self.log(), r"umount .*run/mnt/sda1")
        self.assertFalse(os.path.exists(os.path.join(self.t, "run/mnt/sda1")))

    def test_one_drive_is_opened_at_once(self):
        _, out, _ = self.run_keys(["dump", "back", "dump", "back"], H713_FILES_NO_AUTO="")
        d = self.dumps(out)
        self.assertIn("depth 2", d[0][0])
        self.assertIn("depth 1", d[1][0])

    def test_long_list_scrolls_and_wraps(self):
        big = os.path.join(self.t, "fixture/sda1/Big")
        os.makedirs(big)
        for i in range(30):
            open(os.path.join(big, "f%02d.mkv" % i), "w").close()
        _, out, _ = self.run_keys(["ok", "ok", "up", "dump", "back", "back", "back"])
        d = self.dumps(out)[0]
        self.assertIn("sel 29", d[0])                                      # Up from the first row wraps to the last
        self.assertIn("top 22", d[0])                                      # eight rows shown, the last one at the foot

    def test_page_keeps_to_the_safe_margin(self):
        snap = os.path.join(self.t, "p.pam")
        self.run_keys(["ok", "ok", "snap " + snap, "back", "back", "back"], size="1920x1080")
        data = open(snap, "rb").read()
        hdr_end = data.index(b"ENDHDR\n") + 7
        w, h = 1920, 1080
        px = data[hdr_end:]
        bad, content = 0, 0
        for y in range(h):
            row = px[y * w * 4:(y + 1) * w * 4]
            for x in range(w):
                r, g, b, a = row[x * 4:x * 4 + 4]
                if (r, g, b) != GROUND or a != 255:
                    content += 1
                    if x < 96 or x >= 1824 or y < 54 or y >= 1026:
                        bad += 1
        self.assertGreater(content, 5000)                                  # something was drawn
        self.assertEqual(bad, 0)                                           # and nothing outside the safe 5 %

    def test_launcher_row_is_offered_only_where_there_is_room(self):
        """rootfs/overlay-files/.../h713-files-room: the launcher holds six rows and h713-osd refuses a seventh."""
        room = os.path.join(HERE, "../../../rootfs/overlay-files/usr/local/sbin/h713-files-room")
        d = os.path.join(self.t, "launcher.d")
        os.makedirs(d)
        exe = os.path.join(self.t, "files-bin")
        open(exe, "w").close()
        os.chmod(exe, 0o755)
        env = dict(os.environ, H713_LAUNCHER_D=d, H713_FILES_BIN=exe)

        def put(name, show=None):
            open(os.path.join(d, name), "w").write("label = x\nicon = film\nexec = /bin/true\n" + ("show = %s\n" % show if show else ""))

        for i, n in enumerate(("10-hdmi", "20-kodi", "25-browser", "30-desktop", "50-settings")):
            put(n + ".conf")
        put("40-files.conf", "/bin/true")
        put("45-player.conf", "/bin/false")
        self.assertEqual(subprocess.run([room], env=env).returncode, 0)            # five others: a free row
        put("90-standby.conf", "/bin/true")
        self.assertNotEqual(subprocess.run([room], env=env).returncode, 0)         # six: full
        put("90-standby.conf", "/bin/false")                                       # Standby not offered on this image
        self.assertEqual(subprocess.run([room], env=env).returncode, 0)
        env["H713_FILES_BIN"] = os.path.join(self.t, "not-built")
        self.assertNotEqual(subprocess.run([room], env=env).returncode, 0)         # the program is not in the image


if __name__ == "__main__":
    unittest.main()
