# Powitanie na porcie COM, w SSH i tty2. Na tty1 stan jest stale widoczny, wiec tam go nie ma.
case $- in
  *i*) [ -z "$TMUX" ] && /usr/local/sbin/aptester-dashboard --once ;;
esac
