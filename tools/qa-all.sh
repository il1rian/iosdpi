#!/usr/bin/env bash
# Full local QA gate: contracts, LF, ASan/UBSan suite, Python mocks, iOS statics.
# Run from anywhere:  wsl.exe -e bash ./tools/qa-all.sh
set -u
cd "$(dirname "$0")/.." || exit 2

fail=0
step() { printf '\n=== %s ===\n' "$1"; }

step "locked header contracts"
bash tools/check-contracts.sh || fail=1

step "LF line endings"
bash tools/check-lf.sh || fail=1

step "python mock server syntax"
if [ -f tests/mock_server.py ]; then
  python3 -m py_compile tests/mock_server.py || fail=1
  echo "mock_server.py: OK"
else
  echo "mock_server.py: MISSING"
  fail=1
fi

step "C test suite (ASan + UBSan)"
make -C core clean >/dev/null 2>&1
if make -C core asan; then
  echo "ASAN SUITE: PASS"
else
  echo "ASAN SUITE: FAIL"
  fail=1
fi

step "C test suite (release, -Werror)"
make -C core clean >/dev/null 2>&1
if make -C core test; then
  echo "RELEASE SUITE: PASS"
else
  echo "RELEASE SUITE: FAIL"
  fail=1
fi

step "iOS static validation"
if [ -f tools/validate-ios.py ]; then
  python3 tools/validate-ios.py || fail=1
else
  echo "validate-ios.py: MISSING"
  fail=1
fi

printf '\n=================================\n'
if [ "$fail" -ne 0 ]; then
  echo "QA GATE: FAIL"
  exit 1
fi
echo "QA GATE: PASS"
