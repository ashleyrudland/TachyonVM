#!/bin/sh
# Usage: linux/baselines.sh [x86_64|aarch64] [--source]
# The default uses both official release builds. --source builds the identical
# BloodVM revision with its upstream toolchain and requires /usr/bin/clang.
. "$(dirname "$0")/assets-common.sh"
case $arch in
    x86_64)
        fcsha=400ed33374acad0ab938d0462bfcc4b86a972ea0ae36c8caaab2cf9dc9df5d4a
        vmsha=ced641f97b8c07863b7f55d5f67d56b86bc67dceaf9dda205adf7aa16683f88d ;;
    aarch64)
        fcsha=73ff6d342a3a318c8c233325dbcbc422ee40713ea174d53c190bf76cd2f6d19d
        vmsha=08c52f9a6a27622480a4acdc3a354e85dd081bad2fa5f7f17ad1ae569dddc266 ;;
esac
fc=firecracker-v1.19.0-$arch
fetch "$cache/$fc.tgz" "https://github.com/firecracker-microvm/firecracker/releases/download/v1.19.0/$fc.tgz" "$fcsha"
tar -xzf "$cache/$fc.tgz" -C "$tmp" "release-v1.19.0-$arch/$fc"
install -m 755 "$tmp/release-v1.19.0-$arch/$fc" "$out/firecracker"

case ${2:-} in
    '')
        vm=bloodvm-v0.1.0-$arch
        fetch "$cache/$vm.tgz" "https://github.com/Deepam02/bloodvm/releases/download/v0.1.0/$vm.tgz" "$vmsha"
        tar -xzf "$cache/$vm.tgz" -C "$tmp" "$vm/bloodvm"
        install -m 755 "$tmp/$vm/bloodvm" "$out/bloodvm"
        ;;
    --source)
        zig_setup
        case $(uname -sm) in
            "Darwin arm64") host=macos-arm64; sha=f211878a859e2c230a952092a10b07979783afc18d68ab321f4ea927c3e34355 ;;
            "Linux x86_64") host=linux-x86_64; sha=22bc7b4896607dfc0d69dab91db54416b94367b81646e77d12054f682866ec9a ;;
            "Linux aarch64") host=linux-arm64; sha=d91624e00ac7560d213b17b6e0e44bd147710971a15a4fbd6985bf6efb506d7e ;;
        esac
        [ -x /usr/bin/clang ] || { echo "BloodVM's build needs /usr/bin/clang" >&2; exit 1; }
        cc=blood-0.0.23-$host.tar.gz
        fetch "$cache/$cc" "https://github.com/anomalyco/blood/releases/download/v0.0.23/$cc" "$sha"
        fetch "$cache/bloodvm-source.tar.gz" "https://codeload.github.com/Deepam02/bloodvm/tar.gz/$rev" \
            dd72283713f606fb555f35eaac39113696e750a2c3e759a43ad95cb3537c8088
        mkdir -p "$tmp/cc" "$tmp/src/.toolchain"
        tar -xzf "$cache/$cc" -C "$tmp/cc"
        tar -xzf "$cache/bloodvm-source.tar.gz" --strip-components=1 -C "$tmp/src"
        ln -s "$zigdir" "$tmp/src/.toolchain/zig"
        (cd "$tmp/src" && PATH="$tmp/cc:$PATH" PROGRAMS=bloodvm tools/build-linux.sh "$arch")
        install -m 755 "$tmp/src/.build/bloodvm-$arch" "$out/bloodvm"
        ;;
    *) echo "Expected optional --source" >&2; exit 2 ;;
esac
for file in firecracker bloodvm; do echo "$(digest "$out/$file")  $out/$file"; done
