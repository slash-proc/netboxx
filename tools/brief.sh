#!/bin/sh
# Runs a command, keeps all it prints in a log of its own below build/ and shows only what matters, at most 40 short lines:
#   tools/brief.sh tools/build.sh test
# Several may run at once; the last line names the log. build/last.log is a copy of the one that finished last.
mkdir -p build
log=build/run-$$.log
"$@" > "$log" 2>&1; status=$?
grep -anE 'error|warning:|^FAILED|\*\*\*|Traceback|^  (got|want) |tests passed|checks, |refused|no room|not starting' "$log" | cut -c1-220 | head -38
echo "exit $status; everything is in $log ($(wc -l < "$log") lines)"
cp "$log" "build/last-$$.tmp" && mv "build/last-$$.tmp" build/last.log
find build -maxdepth 1 -name 'run-*.log' -mmin +720 -delete
exit $status
