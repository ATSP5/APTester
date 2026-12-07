# Wirtualna siec LAN i maszyna QEMU do testowania ISO, z narzedziami skanowania.

# hostapd dla goscia wersji archeo (Debian 12 i386): punkt dostepu w tescie Wi-Fi.
FROM --platform=linux/386 i386/debian:bookworm-slim AS guest-i386
RUN mkdir -p /opt/guest-i386 && cd /opt/guest-i386 && apt-get update && apt-get download hostapd

FROM debian:trixie-slim

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      bridge-utils ca-certificates curl dnsutils dnsmasq iperf3 iproute2 jq nmap ovmf ovmf-ia32 \
      python3 qemu-system-x86 qemu-utils samba-common-bin sshpass openssh-client \
      tcpdump \
 && mkdir -p /opt/guest \
 && cd /opt/guest \
 && apt-get download hostapd \
 && rm -rf /var/lib/apt/lists/*
COPY --from=guest-i386 /opt/guest-i386 /opt/guest-i386
