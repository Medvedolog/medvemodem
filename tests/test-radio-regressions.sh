#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# shellcheck disable=SC2046
"${CC:-cc}" -std=gnu99 -Wall -Wextra -Werror -I src -ffunction-sections -fdata-sections \
  $(pkg-config --cflags json-c) tests/test-radio-regressions.c src/radio.c src/mmgr.c \
  -Wl,--gc-sections $(pkg-config --libs json-c) -o "$tmp/radio"
"$tmp/radio"
