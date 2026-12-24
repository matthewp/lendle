#!/bin/sh
# Write the AUR package lendle-bin for a release: PKGBUILD from
# PKGBUILD.in with the release's version and checksums, and the .SRCINFO
# the AUR wants next to it. Needs makepkg (Arch Linux), run as a normal
# user.
#
#   tools/pkg/aur/render.sh VERSION SHA256SUMS OUTDIR
set -eu

version=$1 sums=$2 out=$3
case $version in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) echo "not a release version: $version" >&2; exit 2 ;;
esac
case $version in *-*) echo "pre-releases don't go to the AUR: $version" >&2; exit 2 ;; esac
template=$(dirname "$0")/PKGBUILD.in

sed_args="-e s/@VERSION@/$version/g"
for name in lendle-linux-amd64 lendle-linux-arm64; do
  sum=$(awk -v f="$name.tar.gz" '$2 == f || $2 == "*" f { print $1 }' "$sums")
  case $sum in
    [0-9a-f]*) [ ${#sum} -eq 64 ] || { echo "bad checksum for $name" >&2; exit 1; } ;;
    *) echo "no checksum for $name.tar.gz in $sums" >&2; exit 1 ;;
  esac
  sed_args="$sed_args -e s/@SHA256_$name@/$sum/g"
done
mkdir -p "$out"
# shellcheck disable=SC2086
sed $sed_args "$template" > "$out/PKGBUILD"
if grep -n '@[A-Za-z0-9_-]*@' "$out/PKGBUILD"; then
  echo "unfilled placeholder in PKGBUILD" >&2; exit 1
fi
(cd "$out" && makepkg --printsrcinfo > .SRCINFO)
