#!/usr/bin/env bash
case ${BASH_SOURCE[0]} in
  */*) source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" ;;
  *) source ./require-host-bash.sh ;;
esac || exit $?
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="$(bash "${ROOT_DIR}/scripts/release_version.sh")"
OUT="${1:-${ROOT_DIR}/build/luarocks/softline-${VERSION}-1.rockspec}"
SOFTLINE_GENERATED_PATH="$OUT" source "${BASH_SOURCE[0]%/*}/require-workspace.sh" || exit $?
SOURCE_URL="${SOURCE_URL:-file://.}"
SOURCE_DIR="${SOURCE_DIR:-softline-${VERSION}}"

mkdir -p "$(dirname "${OUT}")"
temporary=$(mktemp "${OUT}.XXXXXX")
trap 'rm -f -- "$temporary"' EXIT
sed \
  -e "s|@VERSION@|${VERSION}|g" \
  -e "s|@SOURCE_URL@|${SOURCE_URL}|g" \
  -e "s|@SOURCE_DIR@|${SOURCE_DIR}|g" \
  "${ROOT_DIR}/softline.rockspec.in" > "$temporary"
chmod =rw "$temporary"
mv -fT -- "$temporary" "${OUT}"
echo "${OUT}"
