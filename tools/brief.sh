#!/bin/sh
# Runs a command, keeps all it prints in build/last.log and shows only what matters, at most 40 short lines:
#   tools/brief.sh tools/build.sh test
mkdir -p build
"$@" > build/last.log 2>&1; status=$?
grep -nE 'error|warning:|^FAILED|\*\*\*|Traceback|^  (got|want) |tests passed|checks, |refused|no room|not starting' build/last.log | cut -c1-220 | head -38
echo "exit $status; everything is in build/last.log ($(wc -l < build/last.log) lines)"
exit $status
