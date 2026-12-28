# Shared setup for the pinned Linux guest and comparison monitors.
set -eu
cd "$(dirname "$0")/.."
root=$PWD
case ${1:-$(uname -m)} in
    x86_64|amd64) arch=x86_64 ;;
    aarch64|arm64) arch=aarch64 ;;
    *) echo "Supported targets: x86_64, aarch64" >&2; exit 2 ;;
esac
out=$root/.assets/linux/$arch
cache=$root/.assets/linux/cache
mkdir -p "$out" "$cache"
tmp=$(mktemp -d "$cache/tmp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
rev=da15244a9f85af3a433de4ce1bbb3e2601c53dc9
base=https://raw.githubusercontent.com/Deepam02/bloodvm/$rev

digest() {
    if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1
}

# Use a staging file so an interrupted download cannot replace a good one.
fetch() {
    if [ -f "$1" ] && [ "$(digest "$1")" = "$3" ]; then return; fi
    curl --proto '=https' -fsSL --retry 3 --max-time 600 "$2" -o "$tmp/download"
    if [ "$(digest "$tmp/download")" != "$3" ]; then
        echo "Checksum mismatch for $2" >&2
        exit 1
    fi
    mv "$tmp/download" "$1"
}

zig_setup() {
    case $(uname -sm) in
        "Darwin arm64")
            scripts/zig.sh
            zigdir=$root/.tools/zig
            ;;
        "Linux x86_64"|"Linux aarch64")
            host=$(uname -m)
            case $host in
                x86_64) zsha=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a ;;
                aarch64) zsha=a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795 ;;
            esac
            package=zig-$host-linux-0.17.1
            zigdir=$cache/$package
            if [ ! -x "$zigdir/zig" ]; then
                fetch "$cache/$package.tar.xz" "https://ziglang.org/download/0.17.1/$package.tar.xz" "$zsha"
                tar -xJf "$cache/$package.tar.xz" -C "$tmp"
                mv "$tmp/$package" "$zigdir"
            fi
            ;;
        *) echo "Use Linux x86_64, Linux aarch64, or macOS arm64 to build the Linux guests." >&2; exit 1 ;;
    esac
    [ "$("$zigdir/zig" version)" = 0.17.1 ] || { echo "Expected Zig 0.17.1" >&2; exit 1; }
}
