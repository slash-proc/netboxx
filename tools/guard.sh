#!/bin/sh
# Stands in front of the compiler in every shared working copy: without a slot from tools/build.sh nothing is compiled.
if [ -z "${NBX_SLOT:-}" ]; then echo "Not compiled: builds go through tools/build.sh, which shares out two computers." >&2; exit 1; fi
if command -v ccache > /dev/null; then exec ccache "$@"; fi
exec "$@"
