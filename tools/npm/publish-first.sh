#!/bin/sh
# Publish lendle's npm packages by hand, from tools/npm/build.sh's tarballs:
# the platform packages first, @matthewp/lendle (the command) last. For the first release on npm,
# before trusted publishing can be set up (npm only lets you add a trusted
# publisher to a package that exists); after that, the release workflow
# publishes (.github/workflows/npm.yaml).
#
#   OTP=123456 tools/npm/publish-first.sh VERSION DIR
#
# Needs `npm login` first, and a fresh one-time password in OTP: npm
# accepts one code for several publishes while it's valid, so all six
# usually go with one. If it runs out partway, run it again with a new
# code: versions already on npm are skipped. Then it prints the commands
# that add each package's trusted publisher.
set -eu

[ $# -eq 2 ] || { echo "usage: OTP=code $0 VERSION DIR" >&2; exit 2; }
version=$1
dir=$2
repo=matthewp/lendle
packages="lendle-linux-x64-gnu lendle-linux-arm64-gnu lendle-darwin-arm64 lendle-freebsd-x64 lendle-wasm32-wasi @matthewp/lendle"
# npm pack names @scope/name's tarball scope-name-VERSION.tgz
tgz() { echo "$dir/$(echo "${1#@}" | tr / -)-$version.tgz"; }

for p in $packages; do
  [ -f "$(tgz "$p")" ] || { echo "missing $(tgz "$p") (tools/npm/build.sh makes it)" >&2; exit 1; }
done
user=$(npm whoami 2>/dev/null) || { echo "not logged in to npm: npm login --auth-type=web" >&2; exit 1; }
echo "publishing lendle $version as $user"
case $version in *-*) tag="--tag next" ;; *) tag= ;; esac

on_npm() { [ "$(npm view "$1@$version" version --prefer-online 2>/dev/null)" = "$version" ]; }

for p in $packages; do
  if on_npm "$p"; then
    echo "$p@$version: already on npm"
    continue
  fi
  [ -n "${OTP:-}" ] || { echo "set OTP to a one-time password from your authenticator" >&2; exit 1; }
  echo "$p@$version: publishing"
  set +e
  # shellcheck disable=SC2086
  npm publish "$(tgz "$p")" --access public $tag --otp="$OTP" > "$dir/publish.log" 2>&1
  s=$?
  set -e
  cat "$dir/publish.log"
  if [ $s -ne 0 ]; then
    if grep -q -e EPUBLISHCONFLICT -e 'cannot publish over' "$dir/publish.log"; then
      echo "$p@$version: already on npm"
    elif grep -q -e EOTP -e 'one-time pass' "$dir/publish.log"; then
      echo "the one-time password ran out or was wrong: run this again with a new one" >&2
      exit 1
    else
      exit $s
    fi
  fi
done
rm -f "$dir/publish.log"

echo
echo "All six are on npm:"
for p in $packages; do
  echo "  https://www.npmjs.com/package/$p/v/$version"
done
cat <<EOF

Trusted publishing: each package needs its own trusted publisher, which
lets the release workflow publish without a token. Release runs call
.github/workflows/npm.yaml from release.yaml, and npm checks the calling
workflow, so the publisher names release.yaml, with no environment.
A new trusted publisher expires unless it's used for a publish within two
days: add them shortly before tagging the next release, then set the
repository variable NPM_TRUSTED to true. Each command needs npm 11.15 or
newer (npx npm@latest is 12) and a one-time password:

EOF
for p in $packages; do
  echo "npx npm@latest trust github $p --file=release.yaml --repo=$repo --allow-publish --yes --otp=CODE"
done
cat <<EOF

Check them with: npx npm@latest trust list <package>
EOF
