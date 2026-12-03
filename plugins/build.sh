#!/bin/bash
# Builds the demo source plugin (and a second copy with another id, for tests) for wasm32 and copies them to
# rust/tests/plugins/, where the core's tests load them. Uses a local rustup toolchain with the
# wasm32-unknown-unknown target when there is one, else the nxzoo-build image plus that target.
set -euo pipefail
cd "$(dirname "$0")"
out=../rust/tests/plugins
mkdir -p "$out"
build='cd demo && cargo build --release --target wasm32-unknown-unknown --target-dir target/plain \
  && cargo build --release --target wasm32-unknown-unknown --features variant --target-dir target/variant'
if command -v rustup >/dev/null && rustup target list --installed | grep -q wasm32-unknown-unknown; then
  bash -c "$build"
else
  docker image inspect nxzoo-build-wasm >/dev/null 2>&1 ||
    printf 'FROM nxzoo-build\nRUN rustup target add wasm32-unknown-unknown\n' | docker build -q -t nxzoo-build-wasm -
  docker run --rm -v "$PWD":/src -v nxzoo-cargo:/opt/cargo/registry -w /src nxzoo-build-wasm bash -c "$build"
fi
cp demo/target/plain/wasm32-unknown-unknown/release/comicat_demo_source.wasm "$out/demo.wasm"
cp demo/target/variant/wasm32-unknown-unknown/release/comicat_demo_source.wasm "$out/demo2.wasm"
ls -l "$out"
