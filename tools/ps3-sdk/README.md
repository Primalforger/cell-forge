# PS3 cross-compiler toolchain (Docker)

Builds the PS3 PPU + SPU cross toolchains (binutils 2.22 + gcc 7.2/newlib) in a Debian 12
container. The build context must contain the `ps3toolchain` checkout at its root.

## Build the image

```powershell
docker build -t cellforge-ps3-toolchain `
  -f D:\web_apps\ps3\cellforge\tools\ps3-sdk\Dockerfile `
  D:\web_apps\ps3\downloads
```

Build context: `D:\web_apps\ps3\downloads` (contains `ps3toolchain/`).

## Compile a test ELF

```powershell
docker run --rm -it `
  -v D:\web_apps\ps3\cellforge\samples:/build/samples `
  cellforge-ps3-toolchain `
  "make -C /build/samples"
```

The toolchain lives at `/usr/local/ps3dev`; PPU compiler `powerpc64-ps3-elf-gcc`,
SPU compiler `spu-gcc`.