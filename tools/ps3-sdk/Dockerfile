FROM debian:12-slim

LABEL maintainer="cellforge"

ENV DEBIAN_FRONTEND=noninteractive

ENV PS3DEV /usr/local/ps3dev
ENV PSL1GHT ${PS3DEV}
ENV PATH ${PATH}:${PS3DEV}/bin:${PS3DEV}/ppu/bin:${PS3DEV}/spu/bin

RUN apt-get -y update && apt-get -y install \
    autoconf \
    bison \
    build-essential \
    ca-certificates \
    flex \
    git \
    libelf-dev \
    libgmp-dev \
    libncurses-dev \
    libtool-bin \
    pkg-config \
    texinfo \
    wget \
    zlib1g-dev \
    && apt-get -y clean autoclean autoremove \
    && rm -rf /var/lib/{apt,dpkg,cache,log}/

WORKDIR /build
COPY ps3toolchain /build/ps3toolchain
WORKDIR /build/ps3toolchain

# Steps 1,2,4,5,6: PPU binutils, PPU gcc+newlib, symlinks, SPU binutils, SPU gcc+newlib.
# psl1ght (008) and ps3libraries (009) are intentionally skipped; add later if needed.
RUN ./toolchain.sh 1 2 4 5 6

WORKDIR /build

ENTRYPOINT ["/bin/bash", "-lc"]