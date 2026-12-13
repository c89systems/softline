#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?

ROOT_DIR=$(cd "${BASH_SOURCE[0]%/*}/.." && pwd -P)
DIST_DIR="${SOFTLINE_DIST_DIR:-${ROOT_DIR}/dist}"
. "${ROOT_DIR}/scripts/release-targets.sh"

VERSION="$(bash "${ROOT_DIR}/scripts/release_version.sh")"
REQUIRE_DARWIN="${SOFTLINE_REQUIRE_DARWIN:-0}"
target_list="${SOFTLINE_PACKAGE_TARGETS:-${SOFTLINE_RELEASE_TARGETS}}"
IFS=$' \t\n' read -r -a targets <<< "${target_list//$'\n'/ }"
darwin_selected=0
BUILT_TARGETS=""
SKIPPED_TARGETS=""
resolver="$ROOT_DIR/scripts/cpkt-toolchains.sh"
package_state="$ROOT_DIR/build/package-state"

for target in "${targets[@]}"; do
  case " ${SOFTLINE_RELEASE_TARGETS} " in
    *" ${target} "*) ;;
    *) echo "ERROR: unknown package target: ${target}" >&2; exit 2 ;;
  esac
  if [[ "$target" == arm64-apple-darwin ]]; then
    darwin_selected=1
  fi
  SOFTLINE_GENERATED_PATH="$DIST_DIR/softline-$VERSION-$target.tar.gz" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
done
SOFTLINE_GENERATED_PATH="$package_state" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
mkdir -p "$package_state"
if [[ "$darwin_selected" == 1 ]]; then
  source "$ROOT_DIR/scripts/darwin-toolchain.sh"
  softline_darwin_defaults "$ROOT_DIR/build/arm64-apple-darwin-release"
  if [[ "$REQUIRE_DARWIN" = 0 && ! -v OSXCROSS_SDKROOT ]]; then
    description=$("$resolver" discover arm64-apple-darwin)
    # A reported root is usable once host MIG is provisioned.
    if grep -qx 'status=missing' <<< "$description" &&
       ! grep -q '^root=' <<< "$description"; then
      echo "SKIP: arm64-apple-darwin: optional osxcross toolchain unavailable"
      printf '%s\n' "$description"
      SKIPPED_TARGETS=" arm64-apple-darwin"
    fi
  fi
  # Standalone packaging always checks Darwin. The final release sources this
  # script in the same operation after its early compile/link check passes.
  if [[ -z "$SKIPPED_TARGETS" &&
        ( ${BASH_SOURCE[0]} == "$0" || ${1:-} != darwin-preflight-passed ) ]]; then
    "$resolver" ensure arm64-apple-darwin >/dev/null
    "$resolver" smoke arm64-apple-darwin "$package_state" "${MACOSX_DEPLOYMENT_TARGET:-}"
  fi
elif [[ "$REQUIRE_DARWIN" = 1 ]]; then
  echo "ERROR: Darwin artifact is required for make release" >&2
  exit 1
fi
: > "$package_state/targets"

for target in "${targets[@]}"; do
  preset="${target}-release"
  build_dir="${ROOT_DIR}/build/${preset}"
  if [[ "$target" == arm64-apple-darwin && -n "$SKIPPED_TARGETS" ]]; then
    continue
  fi
  echo "Building ${target}..."
  if [[ "$target" != arm64-apple-darwin ]]; then
    "$resolver" ensure "$target" >/dev/null
  fi
  configure=(cmake --preset "$preset")
  if [[ "$target" == x86_64-linux-gnu ]]; then
    configure=("$ROOT_DIR/scripts/terminal-test-env.sh" "${configure[@]}")
  fi
  if ! (cd "${ROOT_DIR}"; "${configure[@]}"); then
    echo "ERROR: ${target} failed to configure using its lifecycle toolchain"
    exit 1
  fi
  if ! (cd "${ROOT_DIR}"; cmake --build --preset "${preset}"); then
    echo "ERROR: ${target} failed to build"
    exit 1
  fi
  if [ "${target}" = "x86_64-linux-gnu" ]; then
    if ! ctest --test-dir "${build_dir}" \
      --stop-on-failure --output-on-failure --no-tests=error; then
      echo "ERROR: ${target} release tests failed"
      exit 1
    fi
  fi
  # The matrix has already run the Darwin smoke check.
  (source "$ROOT_DIR/scripts/package-sdk.sh" "$build_dir" "$target" "$DIST_DIR")
  BUILT_TARGETS="${BUILT_TARGETS} ${target}"
  printf '%s\n' "${target}" >> "$package_state/targets"
done

if [ -z "${BUILT_TARGETS}" ]; then
  echo "ERROR: no release targets were packaged"
  exit 1
fi

if [ "${REQUIRE_DARWIN}" = "1" ] &&
   ! printf '%s\n' "${BUILT_TARGETS}" | grep -Eq '(^|[[:space:]])arm64-apple-darwin([[:space:]]|$)'; then
  echo "ERROR: Darwin artifact is required for make release" >&2
  exit 1
fi

echo "Packages created in ${DIST_DIR}/"
ls -la "${DIST_DIR}/"
echo "Built targets:${BUILT_TARGETS}"
if [ -n "${SKIPPED_TARGETS}" ]; then
  echo "Skipped targets:${SKIPPED_TARGETS}"
fi
