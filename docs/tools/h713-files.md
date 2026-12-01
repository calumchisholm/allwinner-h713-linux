# h713-files - a file navigator for USB drives (optional)

For an image without Kodi: a page in the launcher's look that lists the USB drives, walks their folders with the remote and plays a media
file full screen. **Optional**: it is in an image only when the build profile `files` is on (`build-rootfs.sh --profile media,desktop,files`)
and `userspace/h713-files/install.sh TREE` laid the cross-built program (after `install-projekt.sh`, on the same tree); otherwise the image has no program, unit,
user or launcher entry of it - and with the profile but without the program the entry hides itself. Nothing existing is changed for it:
the page's wall, remote and tool code are h713-settings' files compiled into a second program, and the launcher takes its entries from files.

## Keys

| Key | Does |
|---|---|
| Up / Down | move (wraps; eight rows are shown, the header counts `n / total`) |
| OK, Right | a drive: mount it read-only and open it; a folder: go in; a file: play it and the files after it in that folder |
| Back, Left | one level up; at the top of the drives, Back closes the page and the launcher opens again, USB files chosen |
| Home | closes everything, the mode below is on the wall; with `page_exit = launcher` in keys.conf the launcher opens again, USB files chosen |
| Power | h713-power's, as on every page |
| volume, mute | as in the launcher (`h713-tv ctl`) |

A drive that is the only one is opened at once. The focus keys do nothing here. Only media files are listed (video: mkv mp4 m4v mov avi webm ts
m2ts mts mpg mpeg vob wmv flv 3gp ogv divx; audio: mp3 flac ogg oga opus wav m4a aac wma ape mka), folders first, names in natural order
(`Ep 2` before `Ep 10`); hidden entries, `System Volume Information`, `lost+found`, `$RECYCLE.BIN` and names with a line break (they cannot be a line of the playlist) are left out.

## The player

OK on a file writes the folder's media files to `/run/h713-files/play.m3u` and the chosen place to `/run/h713-files/start`, lets go of the
remote and the page, and runs `systemctl start --wait h713-player.service`: **mpv under cage**, a Wayland client of h713-warp like Kodi
(`h713-player-run` is the unit's command; the keys are `/etc/h713/player-input.conf`: OK pause, Left/Right seek 10 s, Up/Down previous and next
file, Back quit). mpv takes `/etc/mpv/mpv.conf` of the `media` profile (VA-API) when it is there.

- **Back, or the end of the list:** mpv exits 0, the unit's `ExecStopPost` hands the status number to `/run/h713-files/last-exit` (it reads at most four characters of the player's file and keeps the digits: the file is the player user's), the page comes back on the same
  file. `h713-files` touches `/run/h713-mode.ended` first, so that h713-keys opens no launcher for this end.
- **A file mpv cannot play:** the page comes back and says what mpv's status means: 1 "The player could not start", 2 "Cannot play NAME",
  3 "Some of the files could not be played" (a later one in the list).
- **Stopped from outside** (the launcher chose another mode, `h713-mode hdmi`, a sleep): no status file; the page does not come back (exit 10), and the drive stays mounted: a sleep ends the player this way, and
  `h713-sleep-post` starts its unit again on the same playlist after the wake.
  The player is a mode unit (`launcher.d/45-player.conf`, `show = /bin/false`: read by h713-keys and h713-mode, never listed), so those ends,
  and `Conflicts=` with Kodi, the browser and the desktop, are the existing machinery's.

## The drives

A block device whose sysfs path runs through a `usb` bus, without partitions or as a partition, 1 MB or more. The label is udev's
(`/dev/disk/by-label`), else `USB drive sda1`. `h713-files` runs as root and mounts under `/run/h713-files/mnt/NAME` with
`ro,nosuid,nodev,noexec` (FAT, exFAT, NTFS: `fmask=0133,dmask=0022`; ext4: `noload`), trying `vfat`, `exfat`, `ntfs3`, `ext4` in that order, each only if
`/proc/filesystems` lists it, and UTF-8 names first, then without when the kernel lacks that charset. Everything is unmounted when the page ends (except after a stop from outside, above). A drive
pulled out under the page, or one replaced by another under the same name, is noticed within a second (the kernel's `diskseq` tells them apart;
the page returns to the drives and says so); its mount is released lazily.

**The kernel of the HY200 profile has `VFAT_FS` and `EXT4_FS` only.** exFAT (most sticks over 32 GB), NTFS and UTF-8 names need `EXFAT_FS`,
`NTFS3_FS` and `NLS_UTF8` in `mainline/patches/kernel/board/hy200_qz713df_a1_defconfig`; not changed here. Until then such a drive says
"Cannot read NAME - a file system this image does not support?", and long VFAT names with letters outside ASCII show in Latin-1.

## The launcher's six rows

The launcher holds six rows and h713-osd answers "error at most 6 rows" to a seventh, after which the launcher would not open at all. The entry's
`show` command, `h713-files-room`, hides it where six other entries are offered (HDMI input, Kodi, Browser, Desktop, Settings and a Standby that this board can do) or
where the program is not in the image. Free a row to get it: `tools/x1bq-stick --lean-launcher` drops Browser and Desktop, or remove an entry's file.

## Exit statuses

As h713-settings ([table](h713-settings.md)): 0 Back at the top (also Home and the idle end with `page_exit = launcher`), 10 Home or the player stopped from outside, 11 Power, 12 no key for `--idle` (300 s),
13 the picture did not come back, 14 h713-osd gone, 15 a signal; 2 to 5 the page did not open.

## Back in the player

The remote's Back reaches mpv through cage as `GO_BACK` (the kernel's KEY_BACK, xkb's XF86Back), so the player's key map names that, next to `BACK`, `XF86Back`, `ESC` and `BS`. Home (`HOMEPAGE`) ends the player with status 8, and the page then does what Home does on the page: the mode below, or with `page_exit = launcher` the launcher (the page itself does not come back).

## Tested

Host tests (27: a fake sysfs, mount, umount and systemctl; the page rendered and measured against the 5 % margin). On an X1BQ with a USB stick: the list of drives and folders, playing, pause, seek, the previous and next file, Back out of the player to the same file, Back and Home to the launcher, and the idle end (`page_exit`).

Not verified: more than one drive at once, drives other than FAT, and `on_start = last`, which would start the player unit after a boot that ended in it (the playlist is gone with `/run`: mpv fails and the launcher opens).
