#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ $# -ne 1 ]]; then
  echo "usage: $0 ARTIFACT_OR_DIRECTORY" >&2
  exit 2
fi
input="$(realpath -- "$1")"
scan_root="$input"
extract_root=""

if [[ -f "$input" ]]; then
  case "$input" in
    *.deb)
      extract_root="$(mktemp -d)"
      dpkg-deb -x "$input" "$extract_root"
      scan_root="$extract_root"
      ;;
    *.tar.zst|*.tar.gz|*.tgz)
      extract_root="$(mktemp -d)"
      tar -xf "$input" -C "$extract_root"
      scan_root="$extract_root"
      ;;
    *.AppImage)
      extract_root="$(mktemp -d)"
      (cd "$extract_root" && "$input" --appimage-extract >/dev/null)
      scan_root="$extract_root/squashfs-root"
      ;;
  esac
fi
cleanup() {
  if [[ -n "$extract_root" ]]; then rm -rf -- "$extract_root"; fi
}
trap cleanup EXIT

forbidden="$(find "$scan_root" -type f \( \
  -name '*.py' -o -name '*.pyc' -o -name '*.pyo' -o \
  -name '*.ts' -o -name '*.tsx' -o -name '*.rs' -o \
  -name '*.map' -o -name '*.c' -o -name '*.cpp' -o -name '*.cc' -o -name '*.o' \
\) -print -quit)"
vcs="$(find "$scan_root" \( -name .git -o -name .svn \) -print -quit)"
if [[ -n "$forbidden" || -n "$vcs" ]]; then
  echo "release contains forbidden source/build material: ${forbidden:-$vcs}" >&2
  exit 1
fi
if rg -a -l --fixed-strings "$repo_root" "$scan_root" >/dev/null 2>&1; then
  echo "release exposes the source checkout path: $repo_root" >&2
  exit 1
fi

echo "source-exclusion scan passed: $input"
