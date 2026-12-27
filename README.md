# VitaGCM

Clean-room, MIT-licensed **Nintendo GameCube OS, DVD ISO/FST, MEM1/ARAM, and Memory Card (`CARD`) HLE library** written in C11 for the PlayStation Vita (`VitaSDK`).

Designed as the OS/storage counterpart to [VitaGCX](https://github.com/hypnomalice/VitaGCX) for GameCube static recompilations and native ports.

## Features

- **DVD ISO / GCM & Extracted Directory Mounting (`vitagcm_dvd.h`)**:
  - Parses standard big-endian GameCube `.iso`/`.gcm` headers (`0xC2339F3D` magic, GameID, DOL offset, FST) and hierarchical FST directory trees.
  - Transparently mounts either a raw `.iso`/`.gcm` disc dump OR an extracted directory tree with identical `DVDOpen` / `DVDFastOpen` / `DVDConvertPathToEntrynum` APIs.
  - Supports both synchronous (`vgcm_dvd_read_sync`) and real background-thread asynchronous reads (`vgcm_dvd_read_async`) with callbacks and status polling.
- **24 MiB `MEM1` + 16 MiB `ARAM` Mirror (`vitagcm_mem.h`)**:
  - Allocates contiguous Vita LPDDR memory (`sceKernelAllocMemBlock`) for GameCube guest RAM (`0x80xxxxxx` cached / `0xC0xxxxxx` uncached translation).
  - Implements `ARStartDMA` (`MRAM→ARAM` and `ARAM→MRAM`), `ARAlloc`, and a 32-byte-aligned `OSAlloc` arena with live peak/DMA telemetry.
- **Crash-Safe Virtual Memory Card (`vitagcm_card.h`)**:
  - Backed by `.gci`-style files in `ux0:data/<title>/saves/` using atomic temp-file-and-rename commits so a crash or power loss never corrupts save slots.
- **GameCube `OS` Timebase & Sync (`vitagcm_os.h`)**:
  - Accurate 40.5 MHz GameCube timebase ticks (`OSGetTime` / `OSGetTick`), lightweight `SceKernelLwMutex` / `SceKernelThread` wrappers (with `pthread` host fallback).

## Building

```sh
cmake -S . -B build \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$VITASDK/arm-vita-eabi"
```

## Host Unit Tests

```sh
gcc -std=c11 -O2 -Wall -Wextra -Werror -DVITAGCM_HOST_ONLY -Iinclude \
  tests/test_vitagcm.c src/vgcm_os.c src/vgcm_mem.c src/vgcm_dvd.c src/vgcm_card.c \
  -lpthread -lm -o /tmp/test_vitagcm && /tmp/test_vitagcm
```

## License

MIT — see [LICENSE](LICENSE).
