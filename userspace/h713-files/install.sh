#!/usr/bin/env bash
# install.sh TREE - lay the USB file navigator's program into an image tree (the profile `files`).
#
# The rest of it - the launcher entries, the player's unit, its user and its key map - comes with the build profile
# (`build-rootfs.sh --profile media,desktop,files`: rootfs/packages-files.txt and rootfs/overlay-files/). This script adds the one
# thing a profile cannot, the cross-built program, and is run after rootfs/install-projekt.sh on the same tree. Nothing else in the
# project knows about it; an image without this step has no program, and the launcher entry then hides itself (h713-files-room).
#
#   userspace/h713-files/install.sh TREE [BINARY]     BINARY defaults to h713-files.aarch64-linux-gnu next to this script
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TREE=${1:?usage: install.sh TREE [BINARY]}
BIN=${2:-$HERE/h713-files.aarch64-linux-gnu}

[[ -d "$TREE" ]] || { echo "install.sh: $TREE is not a directory" >&2; exit 2; }
[[ -x "$BIN" ]] || { echo "install.sh: $BIN is missing -- cross-build it: make -C ${HERE#"$PWD"/} cross SYSROOT=..." >&2; exit 1; }
case $(file -b "$BIN" 2>/dev/null || echo '?') in
*aarch64*) ;;
'?') echo "install.sh: file(1) is missing -- the architecture of $BIN is unchecked" >&2 ;;
*) echo "install.sh: $BIN is not aarch64" >&2; exit 1 ;;
esac
[[ -e "$TREE/etc/h713/launcher.d/40-files.conf" ]] || \
	echo "install.sh: warning: $TREE has no launcher entry of the profile files -- build the tree with --profile media,desktop,files" >&2

install -D -m 0755 "$BIN" "$TREE/usr/local/bin/h713-files"
install -D -m 0644 "$HERE/README.md" "$TREE/usr/local/share/doc/h713-files/README.md"
echo "installed: $TREE/usr/local/bin/h713-files"
