#!/bin/sh
# Builds the package's disc reader: decomp-toolkit (dtk) v1.8.0, unchanged source, for x86_64-pc-windows-gnu.
#
#     sh tools/package/dtk/build_dtk.sh WORKDIR [PORT_CHECKOUT]
#
# Why: decomp-toolkit's own Windows releases are MSVC builds and need Microsoft's VCRUNTIME140.dll, which a fresh
# Windows doesn't have, so a new player couldn't set up from an .iso/.rvz (handoff/PORT_KNOWN_ISSUES_07.md, 12-31).
# This build imports only Windows' own DLLs (kernel32, ntdll, bcryptprimitives and the UCRT api-ms-win-crt-* sets).
#
# Needs, all inside WORKDIR (fetched only when missing; nothing goes on PATH or in the registry):
#   dl/rustup-init.exe   https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-msvc/rustup-init.exe (+ .sha256)
#   rustup/, cargo/      a minimal stable toolchain with gnu host, installed by rustup-init --no-modify-path
#   src/                 git clone --depth 1 --branch v1.8.0 https://github.com/encounter/decomp-toolkit
#                        (crates come from crates.io, one from github.com/bjorn3/rust-ar, by Cargo.lock)
# and MSYS2's UCRT gcc at C:\msys64\ucrt64 for the C parts (zstd, liblzma, bzip2, mimalloc). Rust's own
# self-contained mingw gcc only links, and its libraries point at the old msvcrt.dll, so gcc here both compiles
# the C code and links (-C link-self-contained=no), static (+crt-static): one C runtime, the UCRT.
#
# Paths of this PC are mapped to neutral names (/cargo, /decomp-toolkit) so the exe holds no folder names of ours.
# Output: WORKDIR/out/dtk.exe, its link map WORKDIR/out/dtk.map, and its sha256 printed. With PORT_CHECKOUT the exe
# is also copied to PORT_CHECKOUT/build/tools/dtk-gnu/dtk.exe, where make_package.py looks for it. A new build gets
# a new sha256 (DTK_SHA256 in make_package.py is updated by hand, after the checks in handoff/PORT_DTK_GNU.md).
set -e
[ -n "$1" ] || { echo "usage: build_dtk.sh WORKDIR [PORT_CHECKOUT]"; exit 2; }
mkdir -p "$1"
W=$(cd "$1" && pwd)
WW=$(cygpath -m "$W")                      # L:/x/y form for the path maps
TAG=v1.8.0
COMMIT=af19c923835d5f054619252b8afce6eac29ee7c7
GCC=/c/msys64/ucrt64/bin
[ -x "$GCC/gcc.exe" ] || { echo "build_dtk: MSYS2 UCRT gcc not found at C:\\msys64\\ucrt64"; exit 1; }

export RUSTUP_HOME="$(cygpath -w "$W/rustup")" CARGO_HOME="$(cygpath -w "$W/cargo")"
if [ ! -x "$W/cargo/bin/cargo.exe" ]; then
    mkdir -p "$W/dl"
    if [ ! -f "$W/dl/rustup-init.exe" ]; then
        U=https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-msvc/rustup-init.exe
        curl -sSfL --proto '=https' --tlsv1.2 -o "$W/dl/rustup-init.exe" "$U"
        curl -sSfL --proto '=https' --tlsv1.2 -o "$W/dl/rustup-init.exe.sha256" "$U.sha256"
    fi
    want=$(cut -c1-64 "$W/dl/rustup-init.exe.sha256"); got=$(sha256sum "$W/dl/rustup-init.exe" | cut -c1-64)
    [ "$want" = "$got" ] || { echo "build_dtk: rustup-init.exe sha256 mismatch"; exit 1; }
    (cd "$W" && ./dl/rustup-init.exe -y --no-modify-path --profile minimal \
        --default-host x86_64-pc-windows-gnu --default-toolchain stable)
fi
if [ ! -d "$W/src/.git" ]; then
    git clone -q --depth 1 --branch "$TAG" https://github.com/encounter/decomp-toolkit.git "$W/src"
fi
[ "$(git -C "$W/src" rev-parse HEAD)" = "$COMMIT" ] || { echo "build_dtk: src is not $TAG ($COMMIT)"; exit 1; }
[ -z "$(git -C "$W/src" status --porcelain)" ] || { echo "build_dtk: src has local changes"; exit 1; }

export PATH="$W/cargo/bin:$GCC:$PATH"
export CARGO_TARGET_DIR="$(cygpath -w "$W/target")"
export CC_x86_64_pc_windows_gnu=gcc AR_x86_64_pc_windows_gnu=ar CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER=gcc
CH=$(cygpath -m "$W/cargo"); CHB=$(cygpath -w "$W/cargo"); SR=$(cygpath -m "$W/src"); SRB=$(cygpath -w "$W/src")
export CFLAGS_x86_64_pc_windows_gnu="-ffile-prefix-map=$CH=/cargo -ffile-prefix-map=$CHB=/cargo"
mkdir -p "$W/out"
export RUSTFLAGS="-C target-feature=+crt-static -C link-self-contained=no \
--remap-path-prefix=$CHB=/cargo --remap-path-prefix=$CH=/cargo \
--remap-path-prefix=$SRB=/decomp-toolkit --remap-path-prefix=$SR=/decomp-toolkit \
-C link-arg=-Wl,-Map=$WW/out/dtk.map"
# The cargo line strips the symbol table too: its import-library names spell out the target folder (upstream's MSVC
# exe has none).
cd "$W/src"
nice -n 19 cargo build --locked --profile release-lto --config 'profile.release-lto.strip="symbols"' --target x86_64-pc-windows-gnu -j "${NICECRASH_JOBS:-2}"
cp "$W/target/x86_64-pc-windows-gnu/release-lto/dtk.exe" "$W/out/dtk.exe"
"$W/out/dtk.exe" --version
sha256sum "$W/out/dtk.exe"
if [ -n "$2" ]; then
    mkdir -p "$2/build/tools/dtk-gnu"
    cp "$W/out/dtk.exe" "$2/build/tools/dtk-gnu/dtk.exe"
    echo "copied to $2/build/tools/dtk-gnu/dtk.exe"
fi
