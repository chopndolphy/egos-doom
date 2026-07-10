#!/usr/bin/env bash
#
# setup.sh — download the RISC-V cross-compiler and RISC-V QEMU for your
# platform so you can build and run egos-2k+ / Doom.
#
# Usage:   ./setup.sh
# Then:    source ./env.sh && make qemu
#
# Supports macOS (Intel + Apple Silicon) and Linux/WSL (x64 + arm64/arm).
# Windows users: run this inside WSL (it is detected as Linux).

set -euo pipefail

# Pinned toolchain versions (xpack-dev-tools releases).
GCC_VER="14.2.0-3"
QEMU_VER="8.2.2-1"
GCC_REPO="xpack-dev-tools/riscv-none-elf-gcc-xpack"
QEMU_REPO="xpack-dev-tools/qemu-riscv-xpack"

# Run from the repo root (this script's directory) regardless of cwd.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

# ---- detect platform -------------------------------------------------------
os="$(uname -s)"
arch="$(uname -m)"

case "$os" in
  Darwin) plat_os="darwin" ;;
  Linux)  plat_os="linux" ;;
  *)      echo "Unsupported OS: $os. On Windows, run this inside WSL." >&2; exit 1 ;;
esac

case "$arch" in
  x86_64|amd64)  plat_arch="x64" ;;
  arm64|aarch64) plat_arch="arm64" ;;
  armv7l|armv6l) plat_arch="arm" ;;
  *)             echo "Unsupported CPU architecture: $arch" >&2; exit 1 ;;
esac

# These strings match the actual xpack release asset names, e.g.
# darwin-x64, darwin-arm64, linux-x64, linux-arm64, linux-arm.
plat="${plat_os}-${plat_arch}"
echo ">> Detected platform: $plat  ($os / $arch)"

# ---- pick a downloader -----------------------------------------------------
if command -v curl >/dev/null 2>&1; then
  dl() { curl -fL --retry 3 -o "$1" "$2"; }
elif command -v wget >/dev/null 2>&1; then
  dl() { wget -O "$1" "$2"; }
else
  echo "Need curl or wget to download the toolchains." >&2; exit 1
fi

# ---- sha256 helper ---------------------------------------------------------
if command -v shasum >/dev/null 2>&1; then
  sha256() { shasum -a 256 "$1" | awk '{print $1}'; }
elif command -v sha256sum >/dev/null 2>&1; then
  sha256() { sha256sum "$1" | awk '{print $1}'; }
else
  sha256() { echo ""; }   # no checksum tool: skip verification
fi

# fetch <repo> <version> <name> — downloads + verifies + extracts one xpack tarball.
# $name is the human label ("gcc"/"qemu"); the asset is derived from repo+version+plat.
fetch() {
  local repo="$1" ver="$2" label="$3" prefix="$4"
  local asset="${prefix}-${ver}-${plat}.tar.gz"
  local url="https://github.com/${repo}/releases/download/v${ver}/${asset}"

  # Already extracted? (glob matches whatever folder name it unpacks to.)
  if compgen -G "${prefix}-*/bin" >/dev/null; then
    echo ">> $label already present, skipping."
    return
  fi

  echo ">> Downloading $label: $asset"
  dl "$asset" "$url"

  echo ">> Verifying checksum"
  local want got
  if dl "$asset.sha" "$url.sha" 2>/dev/null; then
    want="$(awk '{print $1}' "$asset.sha")"
    got="$(sha256 "$asset")"
    if [ -n "$got" ] && [ -n "$want" ] && [ "$got" != "$want" ]; then
      echo "   checksum MISMATCH for $asset" >&2
      echo "   expected $want" >&2
      echo "   got      $got" >&2
      exit 1
    fi
    [ -n "$got" ] && echo "   ok ($got)" || echo "   (no local sha tool; skipped)"
    rm -f "$asset.sha"
  else
    echo "   (could not fetch published checksum; skipping verification)"
  fi

  echo ">> Extracting $label"
  tar -zxf "$asset"
  rm -f "$asset"
}

fetch "$GCC_REPO"  "$GCC_VER"  "RISC-V GCC"  "xpack-riscv-none-elf-gcc"
fetch "$QEMU_REPO" "$QEMU_VER" "RISC-V QEMU" "xpack-qemu-riscv"

# ---- verify ----------------------------------------------------------------
echo
echo ">> Toolchains installed. Verifying..."
# shellcheck disable=SC1091
source ./env.sh
riscv-none-elf-gcc --version | head -1
qemu-system-riscv32 --version | head -1

cat <<'EOF'

Setup complete. To build and run:

    source ./env.sh      # once per shell, from the repo root
    make qemu            # boot egos-2k+ in QEMU, then type `doomgeneric`

(macOS: if the first run is blocked by Gatekeeper, allow the binaries under
 System Settings -> Privacy & Security, or run:
   xattr -dr com.apple.quarantine xpack-*  )
EOF
