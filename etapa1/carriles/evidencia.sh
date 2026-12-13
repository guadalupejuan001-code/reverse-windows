#!/usr/bin/env bash
# Publish an evidence folder on its own branch (screenshots, logs, diagnostic).
# Usage: evidencia.sh FOLDER BRANCH
set -euo pipefail
folder="$1"; branch="$2"
cd "$folder"
rm -f ./*.ppm
git init -q -b "$branch"
git config user.name 'github-actions[bot]'
git config user.email '41898282+github-actions[bot]@users.noreply.github.com'
git add -A
git commit -q -m "Evidencia (corrida $GITHUB_RUN_ID, commit $GITHUB_SHA)"
git push -q --force "https://x-access-token:${GITHUB_TOKEN}@github.com/${GITHUB_REPOSITORY}.git" "$branch"
