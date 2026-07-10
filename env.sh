# Source this from the repo root before building:  source ./env.sh
#
# It puts the RISC-V cross-compiler and RISC-V QEMU on your PATH. Download the
# two xpack toolchains (see README.md) and unpack them here in the repo root so
# the directory names below match.

export EGOS=$(pwd)

# macOS (Apple Silicon / Intel):
export PATH=$EGOS/xpack-riscv-none-elf-gcc-14.2.0-3/bin:$PATH
export PATH=$EGOS/xpack-qemu-riscv-8.2.2-1/bin:$PATH

# Linux / WSL (x64): comment out the two macOS lines above and use these instead:
# export PATH=$EGOS/xpack-riscv-none-elf-gcc-14.2.0-3-linux-x64/bin:$PATH
# export PATH=$EGOS/xpack-qemu-riscv-8.2.2-1-linux-x64/bin:$PATH
