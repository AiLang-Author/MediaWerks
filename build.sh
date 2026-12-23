#!/bin/sh
# Build MediaWerks against an already-built Ardour 9.11 prefix.
# On another machine, set PREFIX, SRCROOT, KANSO_FLAT, KASEN_HOST, and X11INC.
set -eu
cd "$(dirname "$0")"
exec make "$@"
