#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p .tools
tmp=$(mktemp .tools/ftlc.XXXXXX)
trap 'rm -f "$tmp"' EXIT
curl --proto '=https' --retry 3 -fsSL https://rysana.com/ftlc/releases/0.4.28/ftlc-a64-macos -o "$tmp"
echo "d96bbd240e80345edba86c61dd2a474fac6a87b543df386fc92f0a9bd8c8deba  $tmp" | shasum -a 256 -c -
chmod 755 "$tmp"
mv "$tmp" .tools/ftlc
