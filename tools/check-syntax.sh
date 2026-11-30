#!/usr/bin/env bash
# Syntax-check every core source (LF only).
set -eu
cd "$(dirname "$0")/.."
for f in core/src/*.c; do
  echo "check $f"
  clang -std=c11 -Wall -Wextra -Werror -D_GNU_SOURCE \
        -Icore/include -Icore/src -fsyntax-only "$f"
done
echo ALL_SYNTAX_OK
