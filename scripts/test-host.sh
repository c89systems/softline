#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
ROOT_DIR=$(cd "${BASH_SOURCE[0]%/*}/.." && pwd)
# The full suite and the focused Darwin checks consume the selected SDK.
# Prepare its pinned host MIG here so CTest and CMake discovery stay read-only.
if [[ $# == 0 || ${1:-} == --darwin ]]; then
  if [[ $# != 0 ]]; then shift; fi
  if [[ -v OSXCROSS_SDKROOT && $(uname -s) == Linux ]]; then
    "$ROOT_DIR/scripts/cpkt-toolchains.sh" ensure arm64-apple-darwin >/dev/null
  fi
fi
cmake -S "$ROOT_DIR/cmake/host-tests" -B "$ROOT_DIR/build/host-tests" -G Ninja
cmake --build "$ROOT_DIR/build/host-tests"
exec ctest --test-dir "$ROOT_DIR/build/host-tests" --stop-on-failure --output-on-failure --no-tests=error "$@"
