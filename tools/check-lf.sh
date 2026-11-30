#!/usr/bin/env bash
# Enforce LF-only line endings on all text sources. LF only.
set -u
cd "$(dirname "$0")/.." || exit 2

bad=0
while IFS= read -r f; do
  # Skip binary files (images, archives, etc.)
  case "$f" in
    *.png|*.jpg|*.jpeg|*.gif|*.ico|*.ipa|*.zip|*.dylib|*.so|*.a|*.o)
      continue ;;
  esac
  if grep -qU $'\r' "$f" 2>/dev/null; then
    echo "CRLF  $f"
    bad=1
  fi
done < <(find . \
  -path ./.git -prune -o \
  -path ./core/build -prune -o \
  -path ./ios/build -prune -o \
  -type f \( \
    -name '*.c' -o -name '*.h' -o -name '*.m' -o -name '*.mm' -o \
    -name '*.swift' -o -name '*.sh' -o -name '*.py' -o -name '*.yml' -o \
    -name '*.yaml' -o -name '*.md' -o -name '*.json' -o -name '*.plist' -o \
    -name '*.pbxproj' -o -name 'Makefile' -o -name '*.xcconfig' -o \
    -name '.gitattributes' -o -name '.gitignore' \
  \) -print)

if [ "$bad" -ne 0 ]; then
  echo "LF CHECK: FAIL"
  exit 1
fi
echo "LF CHECK: PASS"
exit 0
