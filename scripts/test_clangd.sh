#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail
source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "${ROOT_DIR}/build"
LOG_FILE="$(mktemp "${ROOT_DIR}/build/clangd.XXXXXX")"
trap 'rm -f "${LOG_FILE}"' EXIT

if ! command -v clangd >/dev/null 2>&1; then
  echo "ERROR: clangd is required for the selected editor verification gate" >&2
  exit 1
fi

if [ ! -f "${ROOT_DIR}/.clangd" ]; then
  echo "ERROR: missing .clangd" >&2
  exit 1
fi

if [ ! -f "${ROOT_DIR}/build/debug/compile_commands.json" ]; then
  echo "ERROR: missing build/debug/compile_commands.json; run make build-debug" >&2
  exit 1
fi

for path in src/softline.c src/softline_www.c include/softline/softline.h include/softline/www.h; do
  # Parse and index through ordinary project discovery.
  if ! clangd --check="${ROOT_DIR}/${path}" --check-locations=false >"${LOG_FILE}" 2>&1; then
    echo "ERROR: clangd --check failed for ${path}" >&2
    cat "${LOG_FILE}" >&2
    exit 1
  fi
  if ! grep -Fq "Loading config file at ${ROOT_DIR}/.clangd" "${LOG_FILE}" ||
     ! grep -Fq "Loaded compilation database from ${ROOT_DIR}/build/debug/compile_commands.json" "${LOG_FILE}"; then
    echo "ERROR: clangd did not discover the project configuration and database for ${path}" >&2
    cat "${LOG_FILE}" >&2
    exit 1
  fi
  echo "clangd check passed: ${path}"
done
