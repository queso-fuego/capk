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
# Sound: WAYDROID_SOUND=alsa|null|none (see sound_start below; alsa needs pulseaudio).
set -e
RT=${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}
LOG=$RT/waydroid-session.log

die() { echo "waydroid.sh: $*" >&2; exit 1; }
field() { waydroid status 2>/dev/null | awk -v k="$1" -F'\t' '$1 == k":" {print $2}'; }
wake() {
    dbus-send --system --print-reply --dest=id.waydro.Container /ContainerManager \
        id.waydro.ContainerManager.Unfreeze >/dev/null
}

# Sound. Waydroid bind-mounts a PulseAudio socket into Android. WAYDROID_SOUND picks what
# answers on it (default alsa if pulseaudio is installed, else none):
#   alsa   a PulseAudio daemon just for Waydroid, playing into ALSA's default device
#          (WAYDROID_ALSA_DEVICE picks another); desktop apps keep using ALSA directly
#   null   the same daemon with a null sink: no sound, but parec can record what Android plays
#   none   a dead placeholder socket (Waydroid needs the socket to exist)
# The daemon's socket is private to Waydroid ($PULSE_RUNTIME_PATH below), and it loads only
# the two modules named here: no device discovery, no D-Bus, no autospawn.
PULSE_RUNTIME_PATH=$RT/waydroid-pulse
export PULSE_RUNTIME_PATH
PULSE_PID=$PULSE_RUNTIME_PATH/capk.pid
sound_start() {
    mode=${WAYDROID_SOUND:-$(command -v pulseaudio >/dev/null && echo alsa || echo none)}
    sock=$PULSE_RUNTIME_PATH/native
    mkdir -p "$PULSE_RUNTIME_PATH" && chmod 700 "$PULSE_RUNTIME_PATH"
    if [ -f "$PULSE_PID" ] && kill -0 "$(cat "$PULSE_PID")" 2>/dev/null; then
        return 0                        # already running (a second `start`)
    fi
    rm -f "$sock" "$PULSE_PID" "$RT"/waydroid-pulse.log*     # newfile: would add .1, .2, ...
    extra=
    case $mode in
      # Timer-based scheduling (the default; not tsched=0): it adapts the latency to each
      # client, and Android asks for ~21 ms; fixed fragments underrun it, and the HAL then
      # reopens its stream over and over and plays nothing.
      # No rewinds (a safeguard larger than any buffer): through dmix, whose buffer is 341 ms,
      # a rewind could leave Android's sound playing a whole buffer late while PulseAudio
      # reported 5 ms. Without rewinds a stream cannot skip the silence already queued, so
      # suspend the idle sink: a new stream then starts on an empty buffer. Underruns at
      # each resume would otherwise raise the sink's minimum latency for good.
      alsa) sink="module-alsa-sink device=${WAYDROID_ALSA_DEVICE:-default}"
            sink="$sink rewind_safeguard=4194304 fixed_latency_range=yes"
            extra="module-suspend-on-idle timeout=1" ;;
      null) sink="module-null-sink" ;;
      none) python3 -I -c 'import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$sock"
            echo "no sound: placeholder socket $sock"
            return 0 ;;
      *) die "WAYDROID_SOUND is alsa, null or none, not $mode" ;;
    esac
    command -v pulseaudio >/dev/null || die "WAYDROID_SOUND=$mode needs pulseaudio"
    nohup pulseaudio -n --daemonize=no --use-pid-file=no --exit-idle-time=-1 \
        --log-target=newfile:"$RT/waydroid-pulse.log" \
        -L "$sink sink_name=waydroid" ${extra:+-L "$extra"} \
        -L "module-native-protocol-unix socket=$sock auth-anonymous=1" >/dev/null 2>&1 &
    echo $! > "$PULSE_PID"
    i=0
    until [ -S "$sock" ]; do
        kill -0 "$(cat "$PULSE_PID")" 2>/dev/null \
            || { tail -5 "$RT/waydroid-pulse.log" >&2; die "pulseaudio exited (log: $RT/waydroid-pulse.log)"; }
        i=$((i + 1)); [ $i -le 50 ] || die "pulseaudio: no socket after 10 s"
        sleep 0.2
    done
    echo "sound: $mode (pulseaudio for Waydroid, log $RT/waydroid-pulse.log)"
}
sound_stop() {
    [ -f "$PULSE_PID" ] || return 0
    pid=$(cat "$PULSE_PID")
    # wait for it to exit: on the way out it removes its socket, which a quick restart reuses
    if kill "$pid" 2>/dev/null; then
        i=0
        while kill -0 "$pid" 2>/dev/null && [ $i -lt 50 ]; do i=$((i + 1)); sleep 0.1; done
    fi
    rm -f "$PULSE_PID"
}

start() {
    # Android's lmkd needs PSI; kernels built with CONFIG_PSI_DEFAULT_DISABLED need psi=1
    [ -e /proc/pressure/memory ] || die "no /proc/pressure: boot the kernel with psi=1"
    [ -S /run/dbus/system_bus_socket ] || die "no system D-Bus: doas rc-service dbus start"
    pgrep -f 'waydroid container start' >/dev/null \
        || die "container service not running: doas rc-service waydroid-container start"

    if [ "$(field Session)" != RUNNING ]; then
        sound_start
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
  stop)  ip=$(field 'IP address'); waydroid session stop; sound_stop
         case $ip in [0-9]*) adb disconnect "$ip:5555" >/dev/null 2>&1 || true ;; esac ;;
  wake)  wake ;;
  *) sed -n '2,12p' "$0"; exit 2 ;;
esac
