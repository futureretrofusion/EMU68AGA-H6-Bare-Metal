<p align="center">
  <img src="assets/EMU68AGA_H6_README_Banner.webp" alt="EMU68AGA Baremetal H6 splash banner" width="100%">
</p>

# EMU68AGA H6 Bare Metal / StormAGA

Public experimental downstream source snapshot of the Allwinner H6 / Tanix TX6-P port, revision R59 (22 December 2026).

This is the independent experimental StormAGA project, using the Emu68 68k JIT and portable AGA chipset code. It is not an official Emu68 release. No changes have been submitted to upstream. Original Emu68 documentation, authorship and license notices are retained in [README-upstream.md](README-upstream.md), LICENSE, AUTHORS and the source tree.

## State at snapshot

- R45 hardware trace confirmed ARM64 startup, memory/MMU and platform initialization.
- R46 hardware trace confirmed entry to Kickstart and Amiga INTENA access. The execution loop returned prematurely.
- Later local revisions through R59 include chipset/CIA, framebuffer/display, USB HID, SD/RDB boot, audio and pad development. R59 built successfully and its SD installation was verified by the local installer. This snapshot does not establish full hardware functionality.
- R59 firmware SHA-256: `aa83e96a07d4e2a938460ac0e0c0bb258a300c9dcf49ec9e0a0ce475cdb49b67` (see release checksums for the exact digest).

## Build

Use CMake, Ninja, the AArch64 GCC/G++ 15 cross compiler, and the other tool dependencies described by upstream. Vendored dependency sources are included.

```sh
cmake -S . -B build-h6 -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchains/aarch64-linux-gnu.cmake -DCMAKE_BUILD_TYPE=Release -DTARGET=h6 -DVARIANT=none -DH6_BOOT_STAGE=media
cmake --build build-h6
```

The output is Emu68.img.gz. Decompress it to H6EMU59.IMG for the R59 boot script. The h6-boot directory contains the actual R59 boot script, R53 display initializer source/linker script and splash, and a helper to regenerate boot files (requires Python Pillow and U-Boot mkimage). The scripts assume the dedicated TX6-P development card and its existing U-Boot/TF-A boot chain. They do not install a bootloader or partition a disk. Preserve your own backups.

R59 expects an existing TX6-P device tree, H6VID53.BIN, SPLASH53.RAW, AGSMEDIA.BIN and a compatible Amiga RDB disk layout. Private Kickstart ROMs, SysInfo/AGS media, device images, credentials and personal data are excluded. Supply your own authorized media. No full hardware compatibility is claimed.

The upstream GitHub workflow configuration is retained under docs/upstream-github-config for reference without registering workflows in this private repository.

Source provenance: original local Emu68 H6 baseline at 61a61f712abb3f0d62d1ccc544afc74f22134bca; R59 changes from the local Studio Main source tree, checked against h6-boot/R59.sha before copying. The original working tree and card remain untouched.
