#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for mode in new old; do
  flags=()
  if [[ "$mode" == old ]]; then flags+=(-DOLD_API); fi
  for source in test_dongle.cpp test_v2.cpp; do
    g++ -std=c++11 -Wall -Wextra -Wno-misleading-indentation -I mock "${flags[@]}" "$source" -o "$tmp/test"
    echo "Testing mocked ESP-IDF callback API: $mode ($source)"
    "$tmp/test"
  done
done
