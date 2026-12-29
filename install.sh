#!/bin/sh
# Install the native monitor for the current user. Keep the server and its
# matching worker together, even when upgrading a running installation.
set -eu

fail() {
    printf 'TachyonVM: %s\n' "$*" >&2
    exit 1
}

install_tachyonvm() {
    version=v0.1.0
    case "$(uname -s)-$(uname -m)" in
        Linux-x86_64) target=linux-x86_64; sha=504d96b54e303c1eb76508427fc342b2b755e7791772b5b1c0e5a0bd6122c3ef ;;
        Linux-aarch64|Linux-arm64) target=linux-aarch64; sha=4a80545a215220299b82392e4a241252ba3a1d2f8cb3ec441b30f3ea4c3d4d77 ;;
        Darwin-arm64) target=darwin-arm64; sha=a2c64e5dfa50617466f0a31c66d75fcbbfd74c14fcda8b564ad1877714fef1b3 ;;
        *) fail "Use Linux x86-64, Linux ARM64 or macOS on Apple silicon." ;;
    esac

    prefix=${TACHYONVM_PREFIX:-"$HOME/.local"}
    case "$prefix" in /*) ;; *) fail "TACHYONVM_PREFIX must be an absolute path." ;; esac
    bin="$prefix/bin"
    lib="$prefix/lib/tachyonvm"
    name="$version-$target"
    command_path="$bin/tachyonvm"
    marker='# Installed by TachyonVM'
    if [ -L "$command_path" ] || { [ -e "$command_path" ] &&
            { [ ! -f "$command_path" ] || [ "$(sed -n '2p' "$command_path")" != "$marker" ]; }; }; then
        fail "Refusing to replace $command_path. Choose a different TACHYONVM_PREFIX."
    fi

    mkdir -p "$bin" "$lib"
    tmp=$(mktemp -d "$lib/.install.XXXXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    trap 'exit 1' INT HUP TERM
    url="https://github.com/ashleyrudland/TachyonVM/releases/download/$version/tachyonvm-$name.tar.gz"
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 3 "$url" -o "$tmp/archive"
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum < "$tmp/archive")
    else
        actual=$(shasum -a 256 < "$tmp/archive")
    fi
    [ "${actual%% *}" = "$sha" ] || fail "SHA-256 mismatch. No binaries were installed."

    mkdir "$tmp/bundle"
    tar -xzf "$tmp/archive" -C "$tmp/bundle"
    set -- tachyonvm-api tachyonvm-api-worker
    if [ "$target" = darwin-arm64 ]; then set -- "$@" rv-store-api; fi
    for file do
        chmod 755 "$tmp/bundle/$file"
    done
    "$tmp/bundle/tachyonvm-api" --version
    if [ -e "$lib/$name" ] || [ -L "$lib/$name" ]; then
        [ -d "$lib/$name" ] && [ ! -L "$lib/$name" ] || fail "Unexpected file at $lib/$name."
        for file do
            if [ ! -x "$lib/$name/$file" ] || ! cmp -s "$tmp/bundle/$file" "$lib/$name/$file"; then
                fail "Existing $lib/$name/$file differs from the release."
            fi
        done
    else
        mv "$tmp/bundle" "$lib/$name"
    fi

    # Use an explicit path so the server can always find its sibling worker.
    {
        echo '#!/bin/sh'
        echo "$marker"
        # The launcher resolves its own directory at runtime.
        # shellcheck disable=SC2016
        printf 'exec "${0%%/*}/../lib/tachyonvm/%s/tachyonvm-api" "$@"\n' "$name"
    } > "$tmp/command"
    chmod 755 "$tmp/command"
    mv -f "$tmp/command" "$command_path"
    printf 'Installed TachyonVM %s at %s\n' "$version" "$command_path"
}

# Run only after the entire function has arrived when piped into sh.
install_tachyonvm
