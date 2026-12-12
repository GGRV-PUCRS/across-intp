#!/usr/bin/env bash
# check-v0-frozen.sh -- v0-stap-2022 is a frozen snapshot of the original
# 2022 IntP and must never change. Fails if any tracked file under it was
# edited, added or removed relative to ci/v0-stap-2022.sha256.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

expected=ci/v0-stap-2022.sha256
sha256sum --quiet -c "$expected"

diff <(awk '{print $2}' "$expected" | sort) \
     <(git ls-files variants/v0-stap-2022 | sort) \
    || { echo "v0-stap-2022: tracked file set changed" >&2; exit 1; }

echo "v0-stap-2022 unchanged ($(wc -l < "$expected") files)"
