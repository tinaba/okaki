#!/usr/bin/env bash
# Codegen-drift gate input (design §14.1, TF-01).
#
# Extracts a stable, human-reviewable inventory of every schema element
# (files, packages, messages, enums, fields, services, methods) from the
# descriptor set, sorted line-per-element. Any change to proto/ changes this
# file, so a schema edit cannot slip past review unnotified; CI compares the
# generated inventory against the committed golden.
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT

# The decoded output is protoc-version-sensitive; the committed golden was
# generated with this release. CI (ci.yml codegen-drift) pins the same one.
PROTOC_EXPECT="${OKAKI_PROTOC_VERSION:-36.2}"
actual="$(protoc --version)"
if [ "$actual" != "libprotoc $PROTOC_EXPECT" ]; then
  echo "error: protoc $PROTOC_EXPECT required, found '$actual' (set OKAKI_PROTOC_VERSION to override when regenerating the golden)" >&2
  exit 1
fi

protoc --proto_path="$repo_root/proto" --include_imports \
       --descriptor_set_out="$tmp/all.desc" \
       "$repo_root"/proto/okaki/engine/v1/*.proto

protoc --decode=google.protobuf.FileDescriptorSet \
       google/protobuf/descriptor.proto < "$tmp/all.desc" \
  | grep -E '^[[:space:]]*(name|json_name):' \
  | sed -E 's/^[[:space:]]+//; s/:[[:space:]]*"/ /; s/"$//' \
  | sort -u
