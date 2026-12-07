# Srodowisko budowania obrazu ISO.
FROM debian:trixie-slim

# ttyd nie ma pakietu w Debianie 13: statyczny plik z oficjalnego wydania, przypiety suma.
ENV TTYD_VERSION=1.7.7 \
    TTYD_SHA256=8a217c968aba172e0dbf3f34447218dc015bc4d5e59bf51db2f2cd12b7be4f55 \
    MEMTEST_VULKAN_VERSION=0.5.0 \
    MEMTEST_VULKAN_SHA256=0e058c28b9d0d6eb04f5edeebce73e8106f88c4ea307d46e98c715da61117d52

# gcc: narzedzia z src/ sa kompilowane podczas budowania obrazu.
# SDL3, libOpenGL i stb_truetype: test scen 3D (aptester-gpu3d), linkowany z bibliotekami systemu obrazu (ta sama wersja Debiana).
# ALSA i libdrm: test dzwieku (aptester-audio) i grafiki 2D (aptester-gfx2d).
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates curl dosfstools gcc grub-common grub-efi-amd64-bin grub-pc-bin libc6-dev \
      libasound2-dev libdrm-dev libopengl-dev libsdl3-dev libstb-dev pkg-config \
      mmdebstrap mtools squashfs-tools xorriso xz-utils \
 && curl -fsSL -o /opt/ttyd "https://github.com/tsl0922/ttyd/releases/download/${TTYD_VERSION}/ttyd.x86_64" \
 && echo "${TTYD_SHA256}  /opt/ttyd" | sha256sum -c - \
 && chmod 755 /opt/ttyd \
 && curl -fsSL -o /tmp/memtest_vulkan.tar.xz "https://github.com/GpuZelenograd/memtest_vulkan/releases/download/v${MEMTEST_VULKAN_VERSION}/memtest_vulkan-v${MEMTEST_VULKAN_VERSION}_DesktopLinux_X86_64.tar.xz" \
 && echo "${MEMTEST_VULKAN_SHA256}  /tmp/memtest_vulkan.tar.xz" | sha256sum -c - \
 && tar -xf /tmp/memtest_vulkan.tar.xz -C /opt memtest_vulkan \
 && chmod 755 /opt/memtest_vulkan \
 && rm /tmp/memtest_vulkan.tar.xz \
 && mkdir -p /opt/efi /tmp/debs \
 && cd /tmp/debs \
 && apt-get download shim-signed shim-helpers-amd64-signed grub-efi-amd64-signed \
 && for deb in *.deb; do dpkg-deb -x "$deb" /opt/efi; done \
 && rm -rf /tmp/debs /var/lib/apt/lists/*
