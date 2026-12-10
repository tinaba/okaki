#!/usr/bin/env bash
# Install the pinned sccache release binary on a Linux runner that does not
# already ship it (Phase 1 compile cache, issue #115).
#
# Checked in rather than generated inline in the workflow so that every job
# needing the cache installs the same pinned binary: `engine-linux` and
# `clang-tidy` are separate runners, so a script written into one job's
# `$RUNNER_TEMP` is invisible to the other (PR #164 review).
#
# sccache is a compile-object cache and never a correctness input, so every
# failure here leaves sccache absent and the caller falls back to configuring
# without a compiler launcher. mozilla/sccache tags its releases v0.x, so the
# pin names a tag that exists; the published .sha256 is verified before the
# binary is installed, matching how the jobs pin vcpkg and protoc.
set -uo pipefail

version=0.21.0
triple=x86_64-unknown-linux-musl
base="https://github.com/mozilla/sccache/releases/download/v${version}"
archive="sccache-v${version}-${triple}.tar.gz"
dir="${RUNNER_TEMP:-/tmp}/sccache-install"

rm -rf "$dir"
mkdir -p "$dir" || exit 1
curl -sSL --retry 3 -o "$dir/$archive" "$base/$archive" || exit 1
curl -sSL --retry 3 -o "$dir/$archive.sha256" "$base/$archive.sha256" || exit 1
expected="$(cut -d' ' -f1 "$dir/$archive.sha256")"
actual="$(sha256sum "$dir/$archive" | cut -d' ' -f1)"
[ -n "$expected" ] && [ "$expected" = "$actual" ] || exit 1
tar -xzf "$dir/$archive" -C "$dir" || exit 1
install -m 0755 "$dir/sccache-v${version}-${triple}/sccache" /usr/local/bin/sccache || exit 1
rm -rf "$dir"