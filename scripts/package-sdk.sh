#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
ROOT_DIR=$(cd "${BASH_SOURCE[0]%/*}/.." && pwd -P)
[[ $# == 3 ]] || { echo 'Usage: package-sdk.sh verified-build-dir target dist-dir' >&2; exit 2; }
build=$1
target=$2
dist=$3
[[ "$build" == /* ]] || build="$PWD/$build"
SOFTLINE_GENERATED_PATH="$build" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
source "$ROOT_DIR/scripts/release-targets.sh"
[[ " $SOFTLINE_RELEASE_TARGETS " == *" $target "* ]] || { echo 'ERROR: unknown SDK target' >&2; exit 2; }
[[ -f "$build/CMakeCache.txt" ]] || { echo 'ERROR: prepare and verify the SDK producer first' >&2; exit 1; }
producer_source=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt")
[[ -n "$producer_source" && -d "$producer_source" && $(cd "$producer_source" && pwd -P) == "$ROOT_DIR" ]] || {
  echo 'ERROR: SDK producer must belong to this checkout' >&2; exit 1;
}
version=$("$ROOT_DIR/scripts/release_version.sh")
archive="$dist/softline-$version-$target.tar.gz"
SOFTLINE_GENERATED_PATH="$archive" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
stage="$ROOT_DIR/build/package-stage"
payload="$stage/softline-$version-$target"
SOFTLINE_GENERATED_PATH="$payload" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
if [[ $target == arm64-apple-darwin ]]; then
  source "$ROOT_DIR/scripts/darwin-toolchain.sh"
  softline_darwin_tools "$build" stage
  if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    "$ROOT_DIR/scripts/cpkt-toolchains.sh" smoke "$target" "$build" "${MACOSX_DEPLOYMENT_TARGET:-}"
  fi
fi
mkdir -p "$stage" "$dist"
temporary=$(mktemp "$stage/sdk.XXXXXX")
trap 'rm -rf -- "$payload"; rm -f -- "$temporary"' EXIT
rm -rf -- "$payload"
cmake --install "$build" --prefix "$payload"
[[ -f "$payload/include/softline/softline.h" && -f "$payload/share/doc/softline/LICENSE" &&
   -f "$payload/share/softline/package-metadata.json" ]] || { echo 'ERROR: incomplete installed SDK payload' >&2; exit 1; }
[[ -d "$payload/lib" || -d "$payload/lib64" ]] || { echo 'ERROR: installed SDK has no library directory' >&2; exit 1; }
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
  --mode='u+rwX,go+rX,go-w' -cf - -C "$stage" "${payload##*/}" | \
  gzip -n > "$temporary"
# Apply the caller's umask to the finished archive.
chmod =rw "$temporary"
mv -fT -- "$temporary" "$archive"
echo "SDK archive: $archive"
