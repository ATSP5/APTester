#!/usr/bin/env python3
"""Laczy sie z emulowanym portem szeregowym, wpisuje polecenie i szuka jego wyniku."""
import socket
import sys
import time

sock = socket.socket(socket.AF_UNIX)
sock.connect(sys.argv[1])
sock.settimeout(1)
received = b""
deadline = time.time() + 90
next_send = 0
while time.time() < deadline:
    if time.time() >= next_send:
        # Wynik 42 nie pojawia sie w samym poleceniu, wiec echo terminala go nie udaje.
        sock.sendall(b"\recho WYNIK-$((40+2))\r")
        next_send = time.time() + 5
    try:
        received += sock.recv(4096)
    except socket.timeout:
        continue
    if b"WYNIK-42" in received:
        print("ok")
        sys.exit(0)
print(received[-500:].decode(errors="replace"))
sys.exit(1)
