#!/usr/bin/env bash
# WeasyPrint 68.1 renders the versioned HTML and local brand assets.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for title in User Developer; do
  pdf="GhostCell-$title-Manual.pdf"
  weasyprint --pdf-tags "$root/docs/${title,,}-manual.html" "$work/$pdf"
  cp "$work/$pdf" "$root/docs/$pdf"
done
