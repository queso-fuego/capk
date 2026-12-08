#!/bin/sh
# One-time host setup for running capk apps under Waydroid (see scripts/waydroid.sh).
#   scripts/waydroid-setup.sh       check the host, then make the root changes (one doas/sudo)
#   scripts/waydroid-setup.sh -n    dry run: check and say what would change, change nothing
#
# Checks (reported, not fixed): PSI, binder, a Wayland session, adb.
# Root changes, each skipped when already in place:
#   - waydroid init, if the Android images are missing
#   - waydroid.cfg [properties], then `waydroid upgrade --offline` so they take effect:
#       debug.sf.nobootanimation=1  the boot animation plays its whole ending first (~6 s)
#       debug.stagefright.ccodec=4  Codec2 for Android's software codecs; with Waydroid's
#           default (0) the boot sounds decode through OMX, which crashed system_server or
#           SystemUI on some fast boots. Other apps' video then decodes on the CPU.
#   - on kernels without legacy iptables (nftables only): an iptables-restore stand-in in
#     Waydroid's overlay. Android's netd only speaks legacy iptables, fails there and
#     retries for ~4 s at every boot; no rules get installed either way.
# Undo: delete the two lines from /var/lib/waydroid/waydroid.cfg and rerun
# `waydroid upgrade --offline`; delete /var/lib/waydroid/overlay/system/bin/ip*tables-restore.
set -e
WD=/var/lib/waydroid
CFG=$WD/waydroid.cfg
OVL=$WD/overlay/system/bin
PROPS="debug.sf.nobootanimation=1 debug.stagefright.ccodec=4"

# ---------------------------------------------------------------- root part
# $2: 1 to install the iptables stand-in
if [ "$1" = --root ]; then
    [ -e $WD/images/system.img ] || { echo "== waydroid init (downloads the Android images)"; waydroid init; }
    # set PROPS in [properties]; Waydroid itself reads and writes this file with configparser
    if python3 -I - "$CFG" $PROPS <<'EOF'
import configparser, sys
path, props = sys.argv[1], dict(a.split("=", 1) for a in sys.argv[2:])
cfg = configparser.ConfigParser()
cfg.optionxform = str
cfg.read(path)
if not cfg.has_section("properties"):
    cfg.add_section("properties")
changed = [k for k, v in props.items() if cfg["properties"].get(k) != v]
for k in changed:
    cfg["properties"][k] = props[k]
    print("== waydroid.cfg: " + k + " = " + props[k])
if changed:
    with open(path, "w") as f:
        cfg.write(f)
sys.exit(0 if changed else 1)
EOF
    then
        echo "== waydroid upgrade --offline (applies the properties)"
        waydroid upgrade --offline
    fi
    if [ "$2" = 1 ]; then
        mkdir -p $OVL
        stub=$(mktemp)
        cat > "$stub" <<'EOF'
#!/system/bin/sh
# Waydroid stand-in for iptables-restore / ip6tables-restore, for host kernels without
# legacy iptables tables (nftables only), installed by capk's scripts/waydroid-setup.sh.
# The real one fails there and netd retries for ~4 s at boot. netd runs it as
# `iptables-restore --noflush -w -v` and ends each batch with a "#PING" line, which -v
# echoes back; this echoes comment lines and applies nothing.
while IFS= read -r line; do
    case $line in \#*) print -r -- "$line" ;; esac
done
EOF
        for f in iptables-restore ip6tables-restore; do
            if ! cmp -s "$stub" $OVL/$f; then
                install -m 755 "$stub" $OVL/$f
                echo "== installed $OVL/$f"
            fi
        done
        rm -f "$stub"
    fi
    exit 0
fi

# ---------------------------------------------------------------- user part
dry=0
[ "$1" = -n ] && dry=1
warn=0
ok()   { echo "ok    $*"; }
fix()  { echo "FIX   $*"; warn=1; }

command -v waydroid >/dev/null || { echo "waydroid is not installed (Alpine: apk add waydroid waydroid-nftrules)"; exit 1; }
if [ -e /proc/pressure/memory ]; then ok "PSI"
else fix "no /proc/pressure: boot the kernel with psi=1 (Android's lmkd needs PSI; without it Android stops seconds after starting)"
fi
if [ -e /dev/binderfs ] || grep -qw binder /proc/filesystems; then ok "binder"
else fix "no binder in this kernel (CONFIG_ANDROID_BINDER_IPC, CONFIG_ANDROID_BINDERFS)"
fi
if [ -n "$WAYLAND_DISPLAY" ]; then ok "Wayland session"
else fix "no WAYLAND_DISPLAY: Waydroid needs a Wayland compositor (on X11, run one nested, e.g. cage or weston)"
fi
if command -v adb >/dev/null; then ok "adb"
else fix "adb is not installed (make install/run use it)"
fi

# legacy iptables present: the module, or built in (modinfo knows both), or already loaded
if modinfo ip_tables >/dev/null 2>&1 || [ -e /proc/net/ip_tables_names ]; then
    stub=0; ok "legacy iptables in the kernel: no stand-in needed"
else
    stub=1; ok "no legacy iptables in the kernel: using the iptables-restore stand-in"
fi

pending=""
[ -e $WD/images/system.img ] || pending="$pending init"
for p in $PROPS; do
    grep -qxE "${p%%=*} *= *${p#*=}" $CFG 2>/dev/null || pending="$pending ${p%%=*}"
done
if [ $stub = 1 ]; then
    for f in iptables-restore ip6tables-restore; do [ -x $OVL/$f ] || { pending="$pending $f"; break; }; done
fi
if [ -z "$pending" ]; then
    ok "Waydroid already set up"
elif [ $dry = 1 ]; then
    echo "would change (as root):$pending"
else
    root=$(command -v doas || command -v sudo || true)
    [ -n "$root" ] || { echo "needs doas or sudo for:$pending"; exit 1; }
    # the properties apply at Android's next boot; stop a running session first
    if waydroid status 2>/dev/null | grep -q '^Session:.*RUNNING'; then
        echo "== stopping the Waydroid session"; waydroid session stop
    fi
    echo "== root changes ($root):$pending"
    "$root" sh "$(cd "$(dirname "$0")" && pwd)/$(basename "$0")" --root $stub
    echo "done. Per boot: start the system D-Bus and waydroid-container services, then scripts/waydroid.sh start"
    echo "First start only: approve adb in \`waydroid show-full-ui\`"
fi
[ $warn = 0 ] || echo "fix the FIX lines above, or Waydroid will not start"
