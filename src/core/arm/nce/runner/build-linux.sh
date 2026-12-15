#!/usr/bin/env bash
set -euo pipefail

if (( $# < 1 || $# > 3 )); then
    echo "Usage: $0 OUTPUT [CLANG [ARM32_BUILTINS]]" >&2
    exit 2
fi

output=$1
compiler=${2:-clang}
runner_sources=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
arm_target=--target=armv8a-linux-gnueabihf
builtins=${3:-}
if [[ -z "$builtins" ]]; then
    builtins=$("$compiler" "$arm_target" -rtlib=compiler-rt -print-libgcc-file-name)
fi

mkdir -p -- "$(dirname -- "$output")"

# The C code can run while guest FP registers are live. Match Android's freestanding
# ARM mode, soft-float calling convention and load address outside guest memory.
"$compiler" "$arm_target" -fuse-ld=lld -marm -mfloat-abi=soft -O2 -ffreestanding -DCITRA_LINUX_NCE=1 \
    -fno-builtin -fno-stack-protector -fno-pic -fomit-frame-pointer -nostdlib -static \
    -Wl,--image-base=0x70000000,-z,max-page-size=16384,-z,noexecstack,--build-id=none,-e,_start \
    "$runner_sources/runner.c" "$runner_sources/runner_asm.S" "$builtins" -o "$output"
