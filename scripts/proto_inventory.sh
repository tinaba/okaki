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

protoc --proto_path="$repo_root/proto" --include_imports \
       --descriptor_set_out="$tmp/all.desc" \
       "$repo_root"/proto/okaki/engine/v1/*.proto

protoc --decode=google.protobuf.FileDescriptorSet \
       google/protobuf/descriptor.proto < "$tmp/all.desc" \
  | grep -E '^\s*(name|json_name):' \
  | sed -E 's/^\s*//; s/:\s*"/ /; s/"$//' \
  | sort -u
