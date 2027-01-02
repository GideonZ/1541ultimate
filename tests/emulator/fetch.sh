#!/usr/bin/env bash
# Download a pinned tool and unpack it into DIR, without its top directory.
#
#   fetch.sh compiler|ue2emu DIR
#
# The versions and SHA-256 sums are in downloads.sha256.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
what=${1:?usage: fetch.sh compiler|ue2emu DIR}
dir=${2:?usage: fetch.sh compiler|ue2emu DIR}

case $what in
compiler) pattern="xpack-riscv-none-elf-gcc-.*-linux-x64" ;;
ue2emu) pattern="ue2emu-.*-linux-$(uname -m)" ;;
*) echo "fetch.sh: unknown tool $what" >&2; exit 2 ;;
esac
line=$(grep -E "  $pattern\.tar\.gz\$" "$here/downloads.sha256")
file=${line##* }

case $what in
compiler)
    version=${file#xpack-riscv-none-elf-gcc-}
    version=${version%-linux-x64.tar.gz}
    url=https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack/releases/download/v$version/$file
    ;;
ue2emu)
    version=${file#ue2emu-}
    version=${version%%-*}
    url=https://github.com/Jondalar/UE2-C64U-Emulator/releases/download/v$version/$file
    ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL --retry 3 -o "$work/$file" "$url"
(cd "$work" && echo "$line" | sha256sum -c -)
mkdir -p "$dir"
tar -xzf "$work/$file" -C "$dir" --strip-components=1

# The Makefiles call the compiler riscv32-unknown-elf-*.
if [ "$what" = compiler ]; then
    for tool in "$dir"/bin/riscv-none-elf-*; do
        ln -s "${tool##*/}" "$dir/bin/riscv32-unknown-elf-${tool##*/riscv-none-elf-}"
    done
fi
