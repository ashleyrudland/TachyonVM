#!/bin/sh
# The experimental macOS target uses a different executable.
set -eu
cd "$(dirname "$0")/.."
case $(uname -sm) in
    "Linux x86_64") cpu=x64; hash=aa745a5c199ed656c109e4dc41fb6d251168a2a8b29cbc4eab0aae382271665c ;;
    "Linux aarch64") cpu=a64; hash=fec8eab0f11e528699080b9fb5a4b015d2828ad5bbcffb417e34193aec99351f ;;
    *) echo "Use a Linux x86-64 or ARM64 host for KVM." >&2; exit 1 ;;
esac
mkdir -p .tools/linux
dest=.tools/linux/ftlc-$cpu
file=$(mktemp .tools/linux/ftlc.XXXXXX)
trap 'rm -f "$file"' EXIT
curl --proto '=https' -fsSL --retry 3 --max-time 300 \
    "https://rysana.com/ftlc/releases/0.4.28/ftlc-$cpu-linux" -o "$file"
echo "$hash  $file" | sha256sum -c -
chmod 755 "$file"
mv "$file" "$dest"
