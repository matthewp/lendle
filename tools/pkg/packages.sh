#!/bin/sh
# Build the .deb and .rpm packages of a Linux release archive.
#
#   tools/pkg/packages.sh VERSION ARCH ARCHIVE OUTDIR
#
# ARCH is amd64 or arm64. Writes, in OUTDIR, the versioned packages
# (lendle_0.1.3_amd64.deb, lendle-0.1.3-1.x86_64.rpm) and copies without
# the version (lendle_amd64.deb, lendle.x86_64.rpm), so that a release's
# latest/download URL stays the same. A VERSION that isn't a release
# number (dev-1a2b3c4) becomes a pre-release of 0.0.0. Needs nfpm.
set -eu

version=$1 arch=$2 archive=$3 out=$4
case $version in [0-9]*) ;; *) version=0.0.0-$version ;; esac
case $arch in
  amd64) rpmarch=x86_64 ;;
  arm64) rpmarch=aarch64 ;;
  *) echo "unknown arch $arch" >&2; exit 2 ;;
esac

config=$(cd "$(dirname "$0")" && pwd)/nfpm.yaml
mkdir -p "$out"
out=$(cd "$out" && pwd)
archive=$(cd "$(dirname "$archive")" && pwd)/$(basename "$archive")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

tar -C "$work" -xzf "$archive"
mv "$work"/lendle-linux-* "$work/unpacked"
# Debian wants manual pages compressed, with no name or time in the gzip header
gzip -9n < "$work/unpacked/share/man/man1/lendle.1" > "$work/lendle.1.gz"
mkdir "$work/deb" "$work/rpm"
cd "$work"
VERSION=$version ARCH=$arch nfpm package -f "$config" -p deb -t deb/
VERSION=$version ARCH=$arch nfpm package -f "$config" -p rpm -t rpm/

deb=$(ls deb/*.deb) rpm=$(ls rpm/*.rpm)
cp "$deb" "$rpm" "$out/"
cp "$deb" "$out/lendle_$arch.deb"
cp "$rpm" "$out/lendle.$rpmarch.rpm"
ls -l "$out"
