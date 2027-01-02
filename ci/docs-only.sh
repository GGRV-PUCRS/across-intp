#!/usr/bin/env bash
# docs-only.sh BASE HEAD -- prints "true" when every file that changed between the two commits is
# documentation (*.md, CITATION.cff, LICENSE), and "false" in any other case, also when the
# commits cannot be compared. The CI then runs only the guards and the test of the release names.
set -euo pipefail

base=${1:-}
head=${2:-HEAD}
files=$(git diff --name-only --no-renames "$base" "$head" -- 2>/dev/null) || files=
if [[ -z $base || -z $files ]] || grep -qvE '(\.md|^CITATION\.cff|^LICENSE)$' <<< "$files"; then
    echo false
else
    echo true
fi
