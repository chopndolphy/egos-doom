# Source this from the repo root before building:  source ./env.sh
#
# It puts the RISC-V cross-compiler and RISC-V QEMU on your PATH. Run
# ./setup.sh first to download them (they unpack into this directory).
#
# The toolchain directory names differ per platform (xpack strips or keeps the
# platform suffix depending on the build), so we discover them with a glob
# instead of hardcoding — nothing to edit by hand.

export EGOS=$(pwd)

for _bin in "$EGOS"/xpack-riscv-none-elf-gcc-*/bin "$EGOS"/xpack-qemu-riscv-*/bin; do
  [ -d "$_bin" ] && export PATH="$_bin:$PATH"
done
unset _bin

if ! command -v riscv-none-elf-gcc >/dev/null 2>&1; then
  echo "env.sh: riscv-none-elf-gcc not found on PATH." >&2
  echo "        Run ./setup.sh to download the toolchains, and source this from the repo root." >&2
fi
