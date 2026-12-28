#!/bin/sh
# Runs the server, or one of its commands (gl_server --setup-code), always on /data and never as root.
set -e
if [ "$(id -u)" = 0 ]; then
  # A folder of yours keeps its owner. One that belongs to root (Docker just made it) becomes user 1000's.
  [ "$(stat -c %u /data)" = 0 ] && chown 1000:1000 /data
  exec setpriv --reuid="$(stat -c %u /data)" --regid="$(stat -c %g /data)" --clear-groups "$0" "$@"
fi
export HOME=/data
exec /opt/lobbytapes/gl_server --data /data --port "${PORT:-8443}" "$@"
