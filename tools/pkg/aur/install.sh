#!/bin/sh
# Build and install the AUR package in DIR (a PKGBUILD, as rendered by
# render.sh or cloned from the AUR) with makepkg, then check the installed
# lendle with tools/pkg/check.sh. Run on Arch Linux as a normal user who
# can sudo, the way people install from the AUR.
#
#   tools/pkg/aur/install.sh DIR [VERSION]
#
# With VERSION, the installed lendle must be that version and have its
# manual page.
set -eu

check=$(cd "$(dirname "$0")/.." && pwd)/check.sh
dir=$1; shift
(cd "$dir" && makepkg -si --noconfirm)
pacman -Qi lendle-bin | sed -n 's/^Version *: //p'
"$check" "$@"
