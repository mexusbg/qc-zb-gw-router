# Build environment for the WRG1 (RTL8711AM) bridge. The Ameba1 SDK bundles a
# 32-bit GCC 4.8 (2014q3) toolchain, so the image adds the i386 C runtime.
FROM ubuntu:22.04
RUN dpkg --add-architecture i386 \
 && apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      bash bzip2 ca-certificates file gawk git make perl python3 xz-utils \
      libc6:i386 libncurses5:i386 libstdc++6:i386 zlib1g:i386 \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /work
