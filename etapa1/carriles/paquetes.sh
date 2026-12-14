#!/usr/bin/env bash
# These jobs only need the signed Ubuntu archives. Runner images may also
# ship unrelated repositories that are not available on all architectures.
set -euo pipefail
opts=(-o Acquire::Retries=3)
if [[ -s /etc/apt/sources.list.d/ubuntu.sources ]]; then
  opts+=(-o Dir::Etc::sourcelist=/etc/apt/sources.list.d/ubuntu.sources -o Dir::Etc::sourceparts=-)
elif [[ -s /etc/apt/sources.list ]]; then
  opts+=(-o Dir::Etc::sourceparts=-)
fi
sudo apt-get "${opts[@]}" update -qq
sudo apt-get "${opts[@]}" install -y "$@"
