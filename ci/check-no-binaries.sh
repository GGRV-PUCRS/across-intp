#!/usr/bin/env bash
# check-no-binaries.sh -- no tracked file may be an ELF object (D26).
# A committed binary is an older code version built for another host;
# every variant is built from source.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
found=0
while IFS= read -r -d '' f; do
    [ -f "$f" ] || continue
    if [ "$(head -c 4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ]; then
        echo "tracked ELF object: $f" >&2
        found=1
    fi
done < <(git ls-files -z)
if [ "$found" -ne 0 ]; then
    echo "Remove it with 'git rm --cached' and cover it in .gitignore." >&2
    exit 1
fi
echo "no tracked ELF objects"
