# Changelog

## 1.0.0 - 2026-12-27
- Initial clean-room MIT release of VitaGCM:
  - GameCube `.iso`/`.gcm` FST parser + extracted directory mount + background async DVD reader.
  - 24 MiB `MEM1` + 16 MiB `ARAM` memory mirror with `ARStartDMA` and aligned arena allocator.
  - Atomic crash-safe `CARD` memory card save emulation.
  - 40.5 MHz `OS` timebase, mutex, and thread primitives (`SceKernel` on Vita, `pthread` on host).
  - Host `-Werror` unit test suite and GitHub Actions CI.
