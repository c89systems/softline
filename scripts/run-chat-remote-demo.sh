#!/usr/bin/env bash
source "${BASH_SOURCE[0]%/*}/require-host-bash.sh" || exit $?
set -euo pipefail

examples=$1/examples
export SOFTLINE_WEB=1

# Read this owner's readiness lines so a busy port cannot attach the TUI
# to someone else's queue. Keep stdin and the working directory for the TUI.
exec {ready}< <(
  cd "$1/.."
  SOFTLINE_WEB_PORT=$3 exec "$examples/example_queue_owner" "$2" </dev/null
)
owner=$!
cleanup() {
  kill -TERM "$owner" 2>/dev/null || :
  wait "$owner" || :
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

if ! read -r -u "$ready" tag host port || [[ $tag != LISTEN ]] ||
   ! read -r -u "$ready" tag url || [[ $tag != WEB ]]; then
  echo 'Queue owner failed to start. Check QUEUE_PORT and QUEUE_WEB_PORT.' >&2
  exit 1
fi
exec {ready}<&-
printf 'Queue owner %s:%s\nQueue WebUI %s\n' "$host" "$port" "$url"
SOFTLINE_WEB_PORT=$4 "$examples/softline_terminal_supervisor" -- \
  "$examples/example_chat_remote" "$host" "$port"
