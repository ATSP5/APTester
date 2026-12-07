# Funkcje wspolne dla skryptow testowych. Zliczanie zdarzen przed i po tescie pokazuje, co wywolalo obciazenie.
shopt -s nullglob

# Komunikaty jadra o bledach sprzetu od podanego wiersza dziennika.
kernel_mark() { dmesg 2>/dev/null | wc -l; }
kernel_errors_since() {  # wiersz, wzorzec
  dmesg 2>/dev/null | tail -n "+$(($1 + 1))" | grep -Ei "$2" || true
}

throttle_total() {
  local total=0 file value
  for file in /sys/devices/system/cpu/cpu*/thermal_throttle/core_throttle_count; do
    read -r value < "$file" && total=$((total + value))
  done
  echo "$total"
}

cpu_temp() {  # najwyzsza temperatura procesora w stopniach, puste gdy brak czujnika
  local dir name max=0 file value
  for dir in /sys/class/hwmon/hwmon*; do
    read -r name < "$dir/name" 2>/dev/null || continue
    [[ $name == coretemp || $name == k10temp || $name == zenpower ]] || continue
    for file in "$dir"/temp*_input; do
      read -r value < "$file" 2>/dev/null || continue
      ((value > max)) && max=$value
    done
  done
  ((max > 0)) && echo $((max / 1000))
}

cpu_freq_avg() {  # srednia czestotliwosc w MHz
  awk -F: '/^cpu MHz/ { s += $2; n++ } END { if (n) printf "%.0f", s / n }' /proc/cpuinfo
}

edac_totals() {  # "naprawione nienaprawione"
  local ce=0 ue=0 value dir
  for dir in /sys/devices/system/edac/mc/mc[0-9]*; do
    read -r value < "$dir/ce_count" && ce=$((ce + value))
    read -r value < "$dir/ue_count" && ue=$((ue + value))
  done
  echo "$ce $ue"
}
