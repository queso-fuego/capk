#!/bin/sh
# Pair this VM's adb with the host phone over Wireless debugging (one time),
# then connect. On the phone: Settings > Developer options > Wireless debugging.
#   scripts/adb-pair.sh pair    HOST:PAIRPORT  CODE   (from "Pair device with pairing code")
#   scripts/adb-pair.sh connect HOST:PORT              (IP & port shown on the Wireless debugging screen)
set -e
case "$1" in
  pair)    adb pair "$2" "$3" ;;
  connect) adb connect "$2" && adb devices -l ;;
  *) sed -n '2,6p' "$0"; exit 2 ;;
esac
