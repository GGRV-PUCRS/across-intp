#!/usr/bin/env bash
# stap-parse.sh -- parse every SystemTap script (stap pass 1 only). Needs no
# kernel debuginfo and loads nothing. -g allows the embedded C the scripts
# use; the dummy arguments fill the $1..$N the scripts read.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

fail=0
while IFS= read -r f; do
    if stap -g -p1 "$f" 1 1 1 1 1 1 1 1 > /dev/null 2> stap.err; then
        echo "ok    $f"
    else
        echo "FAIL  $f"
        grep -v '^WARNING: Kernel function symbol table missing' stap.err || true
        fail=1
    fi
done < <(git ls-files '*.stp')
rm -f stap.err
exit "$fail"
