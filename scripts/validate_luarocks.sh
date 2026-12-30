#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST_DIR="${SOFTLINE_DIST_DIR:-${ROOT_DIR}/dist}"
[[ "$DIST_DIR" == /* ]] || DIST_DIR="$PWD/$DIST_DIR"
VERSION="$(bash "${ROOT_DIR}/scripts/release_version.sh")"
mkdir -p "${ROOT_DIR}/build"
TMP_DIR="$(mktemp -d "${ROOT_DIR}/build/validate_luarocks.XXXXXX")"
trap 'rm -rf "${TMP_DIR}"' EXIT

ROCKSPEC="${DIST_DIR}/softline-${VERSION}-1.rockspec"
LUA_ARCHIVE="${DIST_DIR}/softline-lua-${VERSION}.tar.gz"
SRC_ROCK="${DIST_DIR}/softline-${VERSION}-1.src.rock"

for f in "${ROCKSPEC}" "${LUA_ARCHIVE}" "${SRC_ROCK}"; do
  if [ ! -f "${f}" ]; then
    echo "ERROR: missing Lua artifact ${f}" >&2
    exit 1
  fi
done

scan_release_paths() {
  artifact="$1"
  path="$2"
  if grep -R -a -F "file://${ROOT_DIR}" "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains live-worktree source URL" >&2
    exit 1
  fi
  if grep -R -a -F "file://${HOME}" "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains local file URL" >&2
    exit 1
  fi
  if grep -R -a -F --include='*.rockspec' 'file://' "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains local file URL" >&2
    exit 1
  fi
  if grep -R -a -E --include='*.rockspec' "url[[:space:]]*=[[:space:]]*['\"]/" "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains absolute source URL" >&2
    exit 1
  fi
  if grep -R -a -F "${ROOT_DIR}" "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains repository path" >&2
    exit 1
  fi
  if grep -R -a -F "${HOME}" "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains home path" >&2
    exit 1
  fi
  if grep -R -a -E '(/tmp/[^[:space:]]*luarocks|luarocks-build-)' "${path}" >/dev/null 2>&1; then
    echo "ERROR: ${artifact} contains package-manager temporary path" >&2
    exit 1
  fi
}

scan_release_paths "$(basename "${ROCKSPEC}")" "${ROCKSPEC}"

tar -xzf "${LUA_ARCHIVE}" -C "${TMP_DIR}"
test -f "${TMP_DIR}/softline-lua-${VERSION}/lua/softline_lua.c"
test -f "${TMP_DIR}/softline-lua-${VERSION}/include/softline/softline.h"
test -f "${TMP_DIR}/softline-lua-${VERSION}/RELEASE_MANIFEST"
scan_release_paths "$(basename "${LUA_ARCHIVE}")" "${TMP_DIR}/softline-lua-${VERSION}"

(
  cd "${TMP_DIR}"
  unzip -q "${SRC_ROCK}" -d srcrock
  test -f "srcrock/softline-${VERSION}-1.rockspec"
  test -f "srcrock/softline-lua-${VERSION}.tar.gz"
  scan_release_paths "$(basename "${SRC_ROCK}")" "srcrock/softline-${VERSION}-1.rockspec"
  tar -xzf "srcrock/softline-lua-${VERSION}.tar.gz" -C srcrock
  test -f "srcrock/softline-lua-${VERSION}/lua/softline_lua.c"
  scan_release_paths "$(basename "${SRC_ROCK}")" "srcrock/softline-lua-${VERSION}"
  cmp "${ROCKSPEC}" "srcrock/softline-${VERSION}-1.rockspec"
  cmp "${LUA_ARCHIVE}" "srcrock/softline-lua-${VERSION}.tar.gz"
)

# The nested tarball was compared byte for byte with this archive above.
cmake "-DDOC_ROOT=$TMP_DIR/softline-lua-$VERSION" -P "$ROOT_DIR/cmake/softline_verify_docs.cmake"
native=$("${ROOT_DIR}/scripts/native-linux-target.sh")
sdk_name="softline-${VERSION}-${native}"
sdk_archive="${DIST_DIR}/${sdk_name}.tar.gz"
lua_build="${ROOT_DIR}/build/local-lua"
if [[ ! -f "$sdk_archive" || ! -x "$lua_build/lua" ]]; then
  echo 'ERROR: Lua artifact verification needs the matching native SDK archive and make lua-test' >&2
  exit 1
fi
tar -xzf "$sdk_archive" -C "$TMP_DIR"
sdk_root="$TMP_DIR/$sdk_name"
sdk_libdir="$sdk_root/lib"
if [[ ! -f "$sdk_libdir/libsoftline.so" ]]; then
  sdk_libdir="$sdk_root/lib64"
fi
sdk_library="$sdk_libdir/libsoftline.so"
if [[ ! -f "$sdk_library" ]]; then
  echo "ERROR: extracted native SDK lacks libsoftline.so in lib/ or lib64/" >&2
  exit 1
fi
toolchain_env=$("${ROOT_DIR}/scripts/cpkt-toolchains.sh" env "$native")
eval "$toolchain_env"
lua_include=$(cat "$lua_build/lua-source-dir.txt")
mkdir "$TMP_DIR/luarocks-tmp"
(
  cd "$TMP_DIR"
  TMPDIR="$TMP_DIR/luarocks-tmp" \
    SOFTLINE_INCLUDE_DIR="$sdk_root/include" SOFTLINE_LIB_DIR="$sdk_libdir" \
    SOFTLINE_LUA_CC="$CC" SOFTLINE_LUA_INCDIR="$lua_include" \
    luarocks --lua-version 5.5 --tree "$TMP_DIR/rocks" install "$SRC_ROCK" --deps-mode=none
)
cmake -S "${ROOT_DIR}/cmake/lua-tests" -B "$TMP_DIR/tests" -G Ninja \
  "-DSOFTLINE_LUA_EXECUTABLE=$lua_build/lua" \
  "-DSOFTLINE_LUA_RELEASE_SYSROOT=$CPKT_SYSROOT" \
  "-DSOFTLINE_LUA_RELEASE_SDK=$sdk_root" \
  "-DSOFTLINE_LUA_RELEASE_LIBRARY=$sdk_library" \
  "-DSOFTLINE_LUA_RELEASE_MODULE=$TMP_DIR/rocks/lib/lua/5.5/softline.so"
ctest --test-dir "$TMP_DIR/tests" --stop-on-failure --output-on-failure --no-tests=error

echo "LuaRocks artifacts verified."
