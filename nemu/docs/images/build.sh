#!/usr/bin/env bash
# Render every images/src/*.dot to images/*.svg with Graphviz.
# Usage: bash nemu/docs/images/build.sh
# Needs: graphviz (dot) and the Noto Sans CJK / Noto Sans Mono CJK fonts for correct text widths.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
for src in "$here"/src/*.dot; do
  out="$here/$(basename "${src%.dot}").svg"
  dot -Tsvg "$src" -o "$out"
  # Graphviz writes a single font name; add fallbacks so the SVG still reads well
  # on machines without the Noto CJK fonts.
  sed -i \
    -e 's/font-family="Noto Sans Mono CJK SC"/font-family="Noto Sans Mono CJK SC, Sarasa Mono SC, Menlo, Consolas, monospace"/g' \
    -e 's/font-family="Noto Sans CJK SC"/font-family="Noto Sans CJK SC, Microsoft YaHei, PingFang SC, sans-serif"/g' \
    "$out"
  echo "rendered $(basename "$out")"
done
