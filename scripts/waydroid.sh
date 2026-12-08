#!/bin/sh
# Run capk apps on this x86_64 Linux desktop under Waydroid (a Wayland compositor is needed).
#   scripts/waydroid.sh start   start the session, wait for Android, connect adb
#   scripts/waydroid.sh stop    stop the session (Android shuts down)
#   scripts/waydroid.sh wake    unfreeze Android if adb hangs
#   scripts/waydroid.sh run PKG [ACTIVITY]   start an app in its own window (make wrun)
# Then, with ANDROID_SERIAL set as `start` prints:  cd apps/hello && make install wrun log
#
# Root steps, once per boot (on demand; this script never uses root):
#   doas rc-service dbus start && doas rc-service waydroid-container start
# Once: `doas waydroid init`, then approve adb in `waydroid show-full-ui`.
set -e
RT=${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}
LOG=$RT/waydroid-session.log

die() { echo "waydroid.sh: $*" >&2; exit 1; }
field() { waydroid status 2>/dev/null | awk -v k="$1" -F'\t' '$1 == k":" {print $2}'; }
wake() {
    dbus-send --system --print-reply --dest=id.waydro.Container /ContainerManager \
        id.waydro.ContainerManager.Unfreeze >/dev/null
}

start() {
    # Android's lmkd needs PSI; kernels built with CONFIG_PSI_DEFAULT_DISABLED need psi=1
    [ -e /proc/pressure/memory ] || die "no /proc/pressure: boot the kernel with psi=1"
    [ -S /run/dbus/system_bus_socket ] || die "no system D-Bus: doas rc-service dbus start"
    pgrep -f 'waydroid container start' >/dev/null \
        || die "container service not running: doas rc-service waydroid-container start"

    # Waydroid bind-mounts the PulseAudio socket; with no sound server, a dead socket will do
    pulse=${PULSE_RUNTIME_PATH:-$RT/pulse}/native
    if [ ! -S "$pulse" ]; then
        mkdir -p "${pulse%/*}"
        python3 -I -c 'import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$pulse"
        echo "no sound server: placeholder socket $pulse"
    fi

    if [ "$(field Session)" != RUNNING ]; then
        nohup waydroid session start >"$LOG" 2>&1 &
        pid=$!
        i=0
        until grep -q 'Android with user 0 is ready' "$LOG"; do
            kill -0 $pid 2>/dev/null || { tail -5 "$LOG" >&2; die "session exited (log: $LOG)"; }
            i=$((i + 1)); [ $i -le 900 ] || die "Android not ready after 180 s (log: $LOG)"
            sleep 0.2
        done
    fi
    [ "$(field Container)" = RUNNING ] || wake

    ip=$(field 'IP address')
    case $ip in [0-9]*) ;; *) die "Android has no IP address yet: try again" ;; esac
    serial=$ip:5555
    # a connection left from an earlier session is dead; adb would retry it only after backoff
    adb disconnect "$serial" >/dev/null 2>&1 || true
    adb connect "$serial" >/dev/null
    i=0
    until [ "$(timeout 5 adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; do
        i=$((i + 1)); [ $i -le 300 ] || die "adb: $serial not ready (approve it in: waydroid show-full-ui)"
        sleep 0.2
    done
    # stop Android from freezing the container when no app window is open (adb would hang)
    waydroid prop set persist.waydroid.suspend false
    echo "Android $(adb -s "$serial" shell getprop ro.build.version.release | tr -d '\r') ready; for adb and make:"
    echo "  export ANDROID_SERIAL=$serial"
}

# Start PKG with the same intent as `make run` (so the two never make a second instance)
# and give it a window. Multi-window mode (persist.waydroid.multi_windows=true): Waydroid
# shows apps named in waydroid.active_apps in their own window, and the app's freeform task
# is resized to fill the display. Otherwise the app shows in the full Android UI window.
run() {
    pkg=${1:?usage: waydroid.sh run PKG [ACTIVITY]}
    act=${2:-android.app.NativeActivity}
    adbsh() { timeout 15 adb shell "$@" | tr -d '\r'; }
    if [ "$(adbsh getprop persist.waydroid.multi_windows)" = true ]; then
        adbsh setprop waydroid.active_apps "$pkg"
        adbsh am start -W -n "$pkg/$act" >/dev/null
        size=$(adbsh wm size | awk '/size:/ {s = $3} END {print s}')   # Override size wins
        task=$(adbsh am stack list | sed -n "s|.*taskId=\([0-9]*\): $pkg/.*|\1|p" | head -n 1)
        [ -n "$task" ] && [ -n "$size" ] || die "no task for $pkg (did it start?)"
        adbsh am task resize "$task" 0 0 "${size%x*}" "${size#*x}"
    else
        adbsh am start -n "$pkg/$act" >/dev/null
        waydroid show-full-ui
    fi
}

case "$1" in
  start) start ;;
  run)   shift; run "$@" ;;
  stop)  ip=$(field 'IP address'); waydroid session stop
         case $ip in [0-9]*) adb disconnect "$ip:5555" >/dev/null 2>&1 || true ;; esac ;;
  wake)  wake ;;
  *) sed -n '2,11p' "$0"; exit 2 ;;
esac
