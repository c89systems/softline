#!/usr/bin/env bash
set -euo pipefail
root=$1
cmake=$2
compiler=$3
otool=$4
abi=$5
toolchain=$6
stale_abi=$((abi - 1))
mkdir -p "$root/build"
work=$(mktemp -d "$root/build/darwin-abi-upgrade.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/legacy"
printf 'int softline_old_abi_fixture(void) { return 0; }\n' > "$work/legacy/fixture.c"
cat > "$work/legacy/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.24)
project(legacy LANGUAGES C)
add_library(legacy SHARED fixture.c)
set_target_properties(legacy PROPERTIES OUTPUT_NAME softline VERSION 0.0.0
  SOVERSION "${LEGACY_ABI}" MACOSX_RPATH ON INSTALL_NAME_DIR "@rpath")
install(TARGETS legacy LIBRARY DESTINATION lib)
CMAKE
args=(-G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_COMPILER=$compiler")
if [[ -n "$toolchain" ]]; then args+=("-DCMAKE_TOOLCHAIN_FILE=$toolchain"); fi
"$cmake" -S "$work/legacy" -B "$work/legacy-build" "${args[@]}" "-DLEGACY_ABI=$stale_abi"
"$cmake" --build "$work/legacy-build"
"$cmake" --install "$work/legacy-build" --prefix "$work/install"
lib="$work/install/lib"
legacy="$lib/libsoftline.$stale_abi.dylib"
install_name() { "$otool" -D "$1" | tail -n 1; }
[[ $(install_name "$legacy") == "@rpath/libsoftline.$stale_abi.dylib" ]]
cp "$legacy" "$work/legacy-copy.dylib"

export SL_VERSION_OVERRIDE=0.0.0
"$cmake" -S "$root" -B "$work/build" "${args[@]}" -DSL_TARGET_ID=arm64-apple-darwin \
  -DSL_BUILD_TESTS=OFF -DSL_BUILD_EXAMPLES=OFF -DSL_BUILD_STATIC=OFF -DCMAKE_INSTALL_LIBDIR=lib
"$cmake" --build "$work/build"
"$cmake" --install "$work/build" --prefix "$work/install"
cmp "$work/legacy-copy.dylib" "$legacy"
[[ $(install_name "$legacy") == "@rpath/libsoftline.$stale_abi.dylib" ]]
[[ $(readlink "$lib/libsoftline.dylib") == "libsoftline.$abi.dylib" ]]
[[ $(install_name "$lib/libsoftline.dylib") == "@rpath/libsoftline.$abi.dylib" ]]
echo 'The untagged Darwin install preserves the older ABI and selects the new ABI.'
