# BruceOS ELF loader fork

This component was vendored from `Tawank/elf_loader` commit
`8dcfc9aca1220c401aabf121968a4996b3e5600d`.

BruceOS adds a size-checked `esp_elf_relocate_xip()` mode. On bus-mirrored
targets it relocates `.text` and `.rodata` through writable work buffers using
their final flash-mapped addresses, commits those sections through caller-owned
storage callbacks, and retains the mapping until `esp_elf_deinit()`. Writable
sections continue to use RAM. The original `esp_elf_relocate()` API remains
RAM-backed.

BruceOS also skips `R_XTENSA_NONE` relocations, which ld can leave as
padding in a shared object's `.rela.dyn` (seen in the LC3 codec library
built by `tools/build_libs.py`).

`esp_elf_relocate_internal()`'s final XIP commit is compiled only with
`CONFIG_ELF_LOADER_BUS_ADDRESS_MIRROR`, like the rest of the XIP mode:
RISC-V targets (ESP32-P4) have no `elf->ptext`, and
`esp_elf_relocate_xip()` is `-ENOTSUP` there.
