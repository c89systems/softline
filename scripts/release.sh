#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
SOFTLINE_SHARED_CACHES_ONLY=1 source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
ROOT_DIR=$(cd "${BASH_SOURCE[0]%/*}/.." && pwd -P)
if [[ $# != 0 ]]; then
  echo 'Usage: release.sh' >&2
  exit 2
fi
cd "$ROOT_DIR"
"$ROOT_DIR/scripts/lifecycle-version-contract.sh"
[[ -z ${SOFTLINE_PACKAGE_TARGETS:-} && -z ${SOFTLINE_DIST_DIR:-} &&
   -z ${SOFTLINE_RELEASE_TARGETS:-} && -z ${SOFTLINE_CHECKSUM_FILE:-} && -z ${SL_VERSION_ROOT:-} ]] || {
  echo 'ERROR: final release refuses partial targets, alternate dist roots or evidence selectors' >&2; exit 1;
}
for tool in cmake ninja bash clang-format clangd pkg-config luarocks valgrind tar gzip zip unzip; do
  command -v "$tool" >/dev/null || { echo "ERROR: required release tool missing: $tool" >&2; exit 1; }
done

# Prepare pinned collections and prove the selected SDK before cleaning.
source "$ROOT_DIR/scripts/release-targets.sh"
darwin_scratch="$ROOT_DIR/build/release-preflight"
SOFTLINE_GENERATED_PATH="$darwin_scratch" source "$ROOT_DIR/scripts/require-workspace.sh" || exit $?
mkdir -p "$darwin_scratch"
resolver="$ROOT_DIR/scripts/cpkt-toolchains.sh"
"$resolver" ensure arm64-apple-darwin >/dev/null
"$resolver" smoke arm64-apple-darwin "$darwin_scratch"
for target in $SOFTLINE_RELEASE_TARGETS; do
  [[ "$target" != arm64-apple-darwin ]] || continue
  "$resolver" ensure "$target" >/dev/null
done
"$ROOT_DIR/scripts/cpkt-aflpp.sh" ensure
make -C "$ROOT_DIR" clean

# Ordinary host/hardening proof stays in the checkout. Delivered source owns
# the native Release lane; other target configurations retain their own graph.
make -C "$ROOT_DIR" prerelease-runtime-checks
cross_targets=
for target in $SOFTLINE_RELEASE_TARGETS; do
  [[ "$target" == x86_64-linux-gnu ]] || cross_targets+=" $target"
done
(
  export SOFTLINE_PACKAGE_TARGETS="$cross_targets" SOFTLINE_REQUIRE_DARWIN=1
  source "$ROOT_DIR/scripts/package.sh" darwin-preflight-passed
)
"$ROOT_DIR/scripts/package-source.sh"
version=$("$ROOT_DIR/scripts/release_version.sh")
source=$("$ROOT_DIR/scripts/extract-release-source.sh" \
  "$ROOT_DIR/dist/softline-$version.tar.gz" "$ROOT_DIR/build/release-source")
SOFTLINE_PACKAGE_TARGETS=x86_64-linux-gnu SOFTLINE_REQUIRE_DARWIN=0 "$source/scripts/package.sh"
mv -- "$source/dist/softline-$version-x86_64-linux-gnu.tar.gz" "$ROOT_DIR/dist/"
"$ROOT_DIR/scripts/release_lua_artifacts.sh"
"$ROOT_DIR/scripts/package-checksums.sh" all
"$ROOT_DIR/scripts/package-verify.sh"
echo "Final clean tagged release verified from delivered source: $version"
