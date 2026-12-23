#!/bin/sh
# Write the Homebrew formula for a release from its SHA256SUMS.
#
#   tools/pkg/formula.sh VERSION SHA256SUMS > lendle.rb
set -eu

version=$1 sums=$2
template=$(dirname "$0")/lendle.rb.in

sed_args="-e s/@VERSION@/$version/g"
for name in lendle-macos-arm64 lendle-linux-amd64 lendle-linux-arm64; do
  sum=$(awk -v f="$name.tar.gz" '$2 == f || $2 == "*" f { print $1 }' "$sums")
  case $sum in
    [0-9a-f]*) [ ${#sum} -eq 64 ] || { echo "bad checksum for $name" >&2; exit 1; } ;;
    *) echo "no checksum for $name.tar.gz in $sums" >&2; exit 1 ;;
  esac
  sed_args="$sed_args -e s/@SHA256_$name@/$sum/g"
done
# shellcheck disable=SC2086
sed $sed_args "$template"
