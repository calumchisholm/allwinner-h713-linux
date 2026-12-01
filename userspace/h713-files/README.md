# h713-files - the USB file navigator

Optional. A launcher entry "USB files" that lists the USB drives, lets the remote walk their folders, and plays a media file full screen
in mpv; Back from the player returns to the list on the same file. The page, its keys, its exit statuses and the image's pieces:
[`docs/tools/h713-files.md`](../../docs/tools/h713-files.md). This directory is the source.

```
main.c      the whole program: the drives (sysfs), the read-only mounts, the lists, the page, the player's hand-over, the host's sink
Makefile    host / test / cross; page.c, input.c and backend.c are h713-settings' files, compiled in from ../h713-settings
tests/      test_files.py: a fake sysfs and stand-in mount, umount and systemctl
```

Purely additive: no existing file of the project is changed for it, and h713-settings and libh713osd are only read (the Makefile compiles
three of the settings' files in). The image gets it in two steps: the build profile `files` (`rootfs/packages-files.txt`,
`rootfs/overlay-files/`) brings the entries, the unit and mpv, and `install.sh TREE` - run after `rootfs/install-projekt.sh` on the same tree -
lays the cross-built program.

```
make host        # the host binary, with the test sink
make test        # 27 host tests
make cross SYSROOT=... FT=...    # the board's binary, as for h713-settings
```
