#!/usr/bin/env bash
set -euo pipefail
root=$1
[[ $(uname -s) == Linux ]] || { echo 'SKIP: Linux shared-library upgrade fixture'; exit 0; }
work=$(mktemp -d "$root/build/libmdf-upgrade.XXXXXX")
trap 'rm -rf "$work"' EXIT
pin=$(sed -n 's/^set(SOFTLINE_TEST_LIBMDF_PIN_VERSION "\([^"]*\)")/\1/p' "$root/cmake/softline_test_libmdf.cmake")
sdk="$work/sdk/libmdf-$pin-x86_64-linux-gnu"
mkdir -p "$work/producer" "$work/consumer"
cat > "$work/producer/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.24)
project(fixture_libmdf VERSION "${FIXTURE_VERSION}" LANGUAGES C)
include(CMakePackageConfigHelpers)
add_library(mdf_shared SHARED mdf.c)
set_target_properties(mdf_shared PROPERTIES OUTPUT_NAME mdf SOVERSION "${GENERATION}")
target_include_directories(mdf_shared INTERFACE $<INSTALL_INTERFACE:include>)
install(TARGETS mdf_shared EXPORT libmdfTargets LIBRARY DESTINATION lib)
install(EXPORT libmdfTargets NAMESPACE libmdf:: DESTINATION lib/cmake/libmdf)
install(FILES mdf.h DESTINATION include/libmdf)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/libmdfConfig.cmake"
  "include(\"\${CMAKE_CURRENT_LIST_DIR}/libmdfTargets.cmake\")\n")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/libmdfConfigVersion.cmake"
  COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/libmdfConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/libmdfConfigVersion.cmake" DESTINATION lib/cmake/libmdf)
CMAKE
printf 'int mdf_fixture(void) { return 0; }\n' > "$work/producer/mdf.c"
cat > "$work/consumer/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.24)
project(mdf_consumer C)
include("${ROOT}/cmake/softline_test_libmdf.cmake")
# Supply synthetic SDK bytes locally; acquisition has its own fixtures.
function(softline_verified_archive component url digest name output)
  set(${output} "${ARCHIVE}" PARENT_SCOPE)
endfunction()
set(SL_TARGET_ID x86_64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH "${CMAKE_CURRENT_SOURCE_DIR}/empty-sysroot")
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
softline_find_test_libmdf("${PROJECT_SOURCE_DIR}")
add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE libmdf::mdf_shared)
CMAKE
cat > "$work/consumer/main.c" <<'C'
#include <libmdf/mdf.h>
#include <stdio.h>
int main(void) { printf("%d\n", MDF_FIXTURE_GENERATION); return mdf_fixture(); }
C
stage_sdk() {
  local generation=$1 version=$2
  printf '#define MDF_FIXTURE_GENERATION %s\nint mdf_fixture(void);\n' "$generation" > "$work/producer/mdf.h"
  cmake -S "$work/producer" -B "$work/producer/build" -G Ninja \
    -DGENERATION="$generation" -DFIXTURE_VERSION="$version"
  cmake --build "$work/producer/build"
  rm -rf "$sdk"
  cmake --install "$work/producer/build" --prefix "$sdk"
  # Match the normalized timestamps in the published SDKs.
  touch -t 197001020000 "$sdk/include/libmdf/mdf.h" "$sdk/lib/libmdf.so.$generation"
  (cd "$work/sdk" && cmake -E tar czf "$work/sdk.tar.gz" "${sdk##*/}")
  if [[ $generation != 1 ]]; then
    printf 'outdated dependency\n' > "$work/consumer/.cache/dependency-contracts/x86_64-linux-gnu/libmdf.txt"
  fi
}
configure_consumer() {
  cmake -S "$work/consumer" -B "$work/consumer/build" -G Ninja \
    -DROOT="$root" -DARCHIVE="$work/sdk.tar.gz"
}
for generation in 1 2; do
  # 0.23.1 is the consumer baseline. A newer compatible package must also link.
  stage_sdk "$generation" "0.23.$generation"
  configure_consumer
  cmake --build "$work/consumer/build"
  actual=$("$work/consumer/build/consumer")
  [[ $actual == "$generation" ]] || {
    echo "SDK upgrade left stale consumer headers: expected $generation, got $actual" >&2
    exit 1
  }
done
stage_sdk 3 0.23.0
if configure_consumer > "$work/incompatible.log" 2>&1; then
  echo 'libmdf below the required baseline was accepted' >&2
  exit 1
fi
grep -Fq 'requested version "0.23.1"' "$work/incompatible.log"
grep -Fq 'version: 0.23.0' "$work/incompatible.log"
echo 'Compatible SDK replacement rebuilt and relinked the consumer; CMake rejected the older SDK.'
