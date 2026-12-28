#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p .assets
tmp=$(mktemp -d "$PWD/.assets/ubuntu.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
base=https://raw.githubusercontent.com/Deepam02/bloodvm/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/workload
for ext in py js; do curl -fsSL --retry 3 "$base/service.$ext" -o "$tmp/service.$ext"; done
echo "22295330ba9c2420c89f91d27dced59d7df62847c6f1959c079a30995b5b2913  $tmp/service.py" | shasum -a 256 -c -
echo "aed922151aae32178a46fa2168e99a1864da0d2f4f55b8826ae7851df0019e59  $tmp/service.js" | shasum -a 256 -c -
cp web/init web/client.py web/root.sh "$tmp"
docker run --rm --platform linux/arm64 -v "$tmp:/work:ro" ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 sh /work/root.sh > "$tmp/ubuntu.gz"
gzip -t "$tmp/ubuntu.gz"
python3 -I .assets/mkcpio.py "$tmp/prefix.cpio" usr=@dir usr/bin=@dir usr/share=@dir dev=@dir dev/console=@node:5:1
cat "$tmp/prefix.cpio" "$tmp/ubuntu.gz" > "$tmp/ubuntu.cpio"
mv "$tmp/ubuntu.cpio" .assets/ubuntu.cpio
