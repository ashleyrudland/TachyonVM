#!/bin/sh
# Test a release from disk, including all installer checks, without GitHub.
set -eu
cd "$(dirname "$0")/.."
export ARCHIVES
ARCHIVES=$(cd "${1:?pass the release archive directory}" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/mock"
cat > "$work/mock/curl" <<'CURL'
#!/bin/sh
set -eu
while [ "$#" -gt 0 ]; do
    case "$1" in
        https://github.com/ashleyrudland/TachyonVM/releases/download/*) archive=${1##*/} ;;
        -o) shift; dest=$1 ;;
    esac
    shift
done
cp "$ARCHIVES/$archive" "$dest"
if [ "${CORRUPT:-0}" = 1 ]; then printf '!' >> "$dest"; fi
CURL
chmod +x "$work/mock/curl"
export PATH="$work/mock:$PATH" HOME="$work/home with spaces"
mkdir "$HOME"
# Download verification must precede extraction and execution.
if CORRUPT=1 sh install.sh >"$work/result" 2>&1; then exit 1; fi
grep -q 'SHA-256 mismatch' "$work/result"
test ! -e "$HOME/.local/bin/tachyonvm"
sh install.sh
sh install.sh
export PATH="$HOME/.local/bin:$PATH"
(cd "$work" && tachyonvm --version | grep 'TachyonVM API')
"$HOME/.local/bin/tachyonvm" --help | grep -q -- '--api-sock'
# Leave a conflicting user-owned binary untouched.
export TACHYONVM_PREFIX="$work/other"
mkdir -p "$TACHYONVM_PREFIX/bin"
echo original >"$TACHYONVM_PREFIX/bin/tachyonvm"
if sh install.sh >"$work/result" 2>&1; then exit 1; fi
grep -q 'Refusing to replace' "$work/result"
grep -qx original "$TACHYONVM_PREFIX/bin/tachyonvm"
echo 'Release install, checksum rejection, reinstall, PATH and conflict handling passed.'
