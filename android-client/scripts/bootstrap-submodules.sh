#!/usr/bin/env bash
# Initialize only the Android build dependencies from the imported Chiaki gitlinks.
# The Sunshine root .gitmodules is intentionally left alone.
set -euo pipefail
root="$(git rev-parse --show-toplevel)"
vendor=android-client/chiaki-up
modules="$root/$vendor/.gitmodules"

deps=(third-party/nanopb third-party/jerasure third-party/gf-complete android/app/src/main/cpp/oboe)
if [[ "${1:-}" == "--with-tests" ]]; then deps+=(test/munit); fi
for rel in "${deps[@]}"; do
    url="$(git config -f "$modules" --get "submodule.$rel.url")"
    entry="$(git -C "$root" ls-tree HEAD -- "$vendor/$rel")"
    read -r mode type sha _ <<< "$entry"
    if [[ "$mode" != 160000 || "$type" != commit || ! "$sha" =~ ^[a-f0-9]{40}$ || "$url" != https://* ]]; then
        echo "Missing or invalid pinned dependency: $rel" >&2
        exit 1
    fi
    target="$root/$vendor/$rel"
    fresh=false
    if [[ ! -e "$target/.git" ]]; then
        mkdir -p "$(dirname "$target")"
        if [[ -e "$target" && -n "$(ls -A "$target")" ]]; then
            echo "Refusing to overwrite nonempty directory: $rel" >&2
            exit 1
        fi
        git clone --no-checkout -- "$url" "$target"
        fresh=true
    fi
    if [[ "$(git -C "$target" remote get-url origin)" != "$url" ]]; then
        echo "Unexpected dependency origin: $rel" >&2
        exit 1
    fi
    if [[ "$fresh" == false && -n "$(git -C "$target" status --porcelain --untracked-files=all)" ]]; then
        echo "Dependency has local changes: $rel" >&2
        exit 1
    fi
    if ! git -C "$target" cat-file -e "$sha^{commit}" 2>/dev/null; then
        git -C "$target" fetch origin "$sha"
    fi
    git -C "$target" checkout --detach "$sha"
    git -C "$target" submodule update --init --recursive
    [[ "$(git -C "$target" rev-parse HEAD)" == "$sha" ]]
done
