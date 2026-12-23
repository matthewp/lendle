#!/bin/sh
# Install lendle from the package repositories at pkg.cgull.org, the way
# the README and the guide say, then check it (tools/pkg/check.sh).
#
#   tools/pkg/repo-install.sh [VERSION]
#
# Run as root on Debian/Ubuntu (apt), Fedora (dnf) or FreeBSD (pkg). The
# system needs curl (or FreeBSD's fetch) and CA certificates.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
if command -v apt-get >/dev/null; then
  install -d -m 0755 /etc/apt/keyrings
  curl -fsSLo /etc/apt/keyrings/cgull.gpg https://pkg.cgull.org/cgull.gpg
  curl -fsSLo /etc/apt/sources.list.d/cgull.sources https://pkg.cgull.org/cgull.sources
  apt-get update
  apt-get install -y lendle
elif command -v dnf >/dev/null; then
  curl -fsSLo /etc/yum.repos.d/cgull.repo https://pkg.cgull.org/cgull.repo
  dnf install -y lendle
elif [ "$(uname)" = FreeBSD ]; then
  mkdir -p /usr/local/etc/pkg/repos /usr/local/etc/pkg/keys
  fetch -o /usr/local/etc/pkg/keys/cgull.pub https://pkg.cgull.org/freebsd/cgull.pub
  fetch -o /usr/local/etc/pkg/repos/cgull.conf https://pkg.cgull.org/freebsd/cgull.conf
  pkg update
  pkg install -y lendle
  # FreeBSD's compilers don't search /usr/local/include by themselves
  export LENDLE_INCLUDE=/usr/local/include
else
  echo "no apt, dnf or FreeBSD pkg here" >&2
  exit 2
fi
"$here/check.sh" "$@"
