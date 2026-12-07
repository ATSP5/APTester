"""Sprawdzanie i naprawa rozruchu oraz plikow systemowych Windows 10/11, Ubuntu i Debiana z systemu live.

Moduly:
  util     wspolne funkcje: dziennik, polecenia, montowanie, wynik
  disk     tablice partycji (MBR, GPT), sektory rozruchowe (NTFS, FAT), rozpoznanie systemu plikow
  regf     odczyt plikow rejestru Windows (hive) i BCD
  pe       pliki PE, skrot Authenticode, katalogi podpisow (.cat)
  windows  kontrola i naprawa Windows
  linux    kontrola i naprawa Debiana i Ubuntu (dpkg, GRUB, initramfs)
  media    wyszukiwanie nosnikow instalacyjnych i plikow na nich
  cli      polecenia: scan, repair, media
"""
