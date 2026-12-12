#!/usr/bin/env bash
# check-private-names.sh -- fail if tracked text files name private hosts or
# addresses. The patterns are not kept in the repository: they come from the
# PRIVATE_NAME_PATTERNS secret, one extended regex per line. Without it (fork
# pull requests, local runs) the check is skipped.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

if [ -z "${PRIVATE_NAME_PATTERNS:-}" ]; then
    echo "PRIVATE_NAME_PATTERNS not set; skipping"
    exit 0
fi

patterns=$(mktemp)
trap 'rm -f "$patterns"' EXIT
printf '%s\n' "$PRIVATE_NAME_PATTERNS" | sed '/^[[:space:]]*$/d' > "$patterns"

# Print file:line only, never the matched text, so the log stays clean.
if git grep -I -n -i -E -f "$patterns" -- . | cut -d: -f1,2 | sort -u | grep .; then
    echo "private host names or addresses found at the lines above" >&2
    exit 1
fi
echo "no private host names or addresses"
