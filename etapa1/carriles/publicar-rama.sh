#!/usr/bin/env bash
# Publish an orphan artifact commit from the current directory. Read both
# tips together so a late job cannot replace a newer build between checks.
set -euo pipefail
target="refs/heads/$1"
git check-ref-format "$target"
remote="https://x-access-token:${GITHUB_TOKEN}@github.com/${GITHUB_REPOSITORY}.git"
refs=$(git ls-remote --refs "$remote" "$GITHUB_REF" "$target")
tip() { awk -v ref="$1" '$2 == ref { print $1 }' <<< "$refs"; }

if [[ "$GITHUB_EVENT_NAME" == push && "$(tip "$GITHUB_REF")" != "$GITHUB_SHA" ]]; then
  echo "Omitida $1. La rama de origen ya avanzó desde $GITHUB_SHA."
  echo "vigente=false" >> "$GITHUB_OUTPUT"
  exit 0
fi
# An empty expected SHA means the target must still be absent.
git push -q --force-with-lease="$target:$(tip "$target")" "$remote" "HEAD:$target"
echo "vigente=true" >> "$GITHUB_OUTPUT"
