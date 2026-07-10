# doomgeneric — attribution & license

The code in this directory is **not** covered by the MIT `LICENSE` at the
repository root. It is derived from Doom and distributed under the
**GNU General Public License, version 2**.

Sources:

- **doomgeneric** — https://github.com/ozkl/doomgeneric (a minimal, portable
  Doom source port designed to make porting to new platforms easy).
- **Doom** — the id Software Doom source code, released under the GNU GPL v2.
- **OPL / MIDI music emulation** (`i_oplmusic.c`, `opl/*`, `midifile.c`) —
  adapted from [Chocolate Doom](https://www.chocolate-doom.org/), GNU GPL v2.
- **`DOOM1.WAD`** — the shareware Doom IWAD, which id Software permits to be
  freely redistributed.

## Additions for this project

`doomgeneric_egos.c` (the egos-2k+ platform backend) and `i_egossound.c` (the
egos sound module) were written for this project. They link against the OS
syscalls added elsewhere in this repository. As derivatives of the doomgeneric
codebase, they are likewise offered under the GNU GPL v2.

See <https://www.gnu.org/licenses/old-licenses/gpl-2.0.html> for the full
license text.
