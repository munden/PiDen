#!/usr/bin/env bash
# PiDen installer for Raspberry Pi OS Lite (Debian 13 "Trixie") 64-bit on a Raspberry Pi Zero 2 W.
#
#   git clone https://github.com/munden/PiDen ~/PiDen && ~/PiDen/install.sh
#
# Run it as your normal user, not as root. It asks sudo for the root parts. Safe to run again.
# See docs/pi-setup.md. Status: written without a Pi at hand; every device-facing step is
# "untested on the device" until someone runs it there.
set -euo pipefail

HELPER=/usr/local/sbin/piden-root
CONF=/etc/piden.conf
SUDOERS=/etc/sudoers.d/piden
UDEV_RULE=/etc/udev/rules.d/70-piden.rules
UNITS=(piden.service piden-web.service)
BOOT=/boot/firmware
STATE_DIR=/var/lib/piden
GROUPS_WANTED=(video render input audio netdev bluetooth)

# Packages every PiDen install needs (kept small on purpose).
APT_REQUIRED=(
    build-essential pkg-config git make python3 ca-certificates sudo
    libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev libsdl2-2.0-0
    libgles2 libegl1 libgbm1 libdrm2 libgl1-mesa-dri libegl-mesa0
    fonts-dejavu-core alsa-utils
    network-manager wpasupplicant bluez rfkill
)
# Nice to have; installed only when the archive offers them, never an error.
APT_OPTIONAL=(libraspberrypi-bin avahi-daemon)

say() { printf '==> %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

usage() {
    cat <<'EOF'
Usage: install.sh [options]

  (no option)         full install or repair
  --post-update       after a git update: refresh units / udev rule / sudoers through piden-root
                      (no prompts, no TTY needed, no apt)
  --status            show what is installed and running
  --uninstall         remove units, helper, sudoers file and udev rule (your data stays)
  --quiet-boot        hide the rainbow splash and boot text (edits cmdline.txt and config.txt)
  --undo-quiet-boot   put them back
  --no-swap           do not set up zram swap even when the system has no swap
  --force             continue on a machine that is not 64-bit ARM
  -h, --help          this text
EOF
}

MODE=install
FORCE=0
NO_SWAP=0
while [ $# -gt 0 ]; do
    case $1 in
        --post-update) MODE=post-update ;;
        --status) MODE=status ;;
        --uninstall) MODE=uninstall ;;
        --quiet-boot) MODE=quiet-boot ;;
        --undo-quiet-boot) MODE=undo-quiet-boot ;;
        --no-swap) NO_SWAP=1 ;;
        --force) FORCE=1 ;;
        -h | --help) usage; exit 0 ;;
        *) usage >&2; die "unknown option: $1" ;;
    esac
    shift
done

[ "$(id -u)" -ne 0 ] || die "run install.sh as your normal user, not as root (it uses sudo where needed)"

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
USER_NAME=$(id -un)
USER_ID=$(id -u)
HOME_DIR=$(getent passwd "$USER_NAME" | cut -d: -f6)
for v in "$REPO" "$USER_NAME" "$HOME_DIR"; do
    case $v in
        *[!A-Za-z0-9._/-]* | '') die "'$v' contains characters other than letters, digits and . _ / - ; use a plain user name and path" ;;
    esac
done

# ------------------------------------------------------------------------------------------------
# helpers
# ------------------------------------------------------------------------------------------------

pkg_installed() { dpkg-query -W -f='${Status}' "$1" 2>/dev/null | grep -q '^install ok installed$'; }
pkg_candidate() { [ -n "$(apt-cache policy "$1" 2>/dev/null | awk '/Candidate:/ && $2 != "(none)" {print $2}')" ]; }

missing_packages() { # prints names of required packages that are not installed
    local p
    for p in "${APT_REQUIRED[@]}"; do pkg_installed "$p" || echo "$p"; done
}

ip_address() { hostname -I 2>/dev/null | awk '{print $1}'; }

web_address() {
    local u ip
    u=""
    if [ -x "$REPO/bin/pidenctl" ]; then u=$("$REPO/bin/pidenctl" web url 2>/dev/null || true); fi
    if [ -z "$u" ]; then
        ip=$(ip_address)
        [ -n "$ip" ] && u="http://$ip/"
    fi
    printf '%s' "$u"
}

check_system() {
    local arch model
    arch=$(dpkg --print-architecture 2>/dev/null || echo unknown)
    if [ "$arch" != arm64 ]; then
        if [ "$FORCE" = 1 ]; then warn "architecture is $arch, not arm64 (continuing because of --force)"
        else die "this is a $arch system; PiDen needs 64-bit Raspberry Pi OS (arm64). Use --force to try anyway."; fi
    fi
    if [ -r /proc/device-tree/model ]; then
        model=$(tr -d '\0' </proc/device-tree/model)
        case $model in
            *"Zero 2"*) ;;
            *) warn "this is a '$model', not a Raspberry Pi Zero 2 W. PiDen is tuned for the Zero 2 W; other boards may work but are not what it is tested for." ;;
        esac
    else
        warn "cannot read /proc/device-tree/model; not a Raspberry Pi?"
    fi
    # shellcheck disable=SC1091
    if ! ( . /etc/os-release && [ "${ID:-}" = debian ] && [ "${VERSION_ID:-}" = 13 ] ); then
        warn "the OS is not Debian 13 (Trixie). PiDen is written for Raspberry Pi OS Lite based on Trixie."
    fi
    if [ ! -d "$BOOT" ]; then warn "$BOOT does not exist; boot settings cannot be checked or changed"; fi
}

need_sudo() {
    if ! sudo -n true 2>/dev/null; then
        [ -t 0 ] || die "sudo needs a password and there is no terminal to ask for it"
        say "sudo will ask for your password"
        sudo -v
    fi
}

# Replace/insert KEY=VALUE in [SECTION] of an ini file. Prints the new file on stdout.
ini_set() { # file section key value
    awk -v sec="$2" -v key="$3" -v val="$4" '
        function is_header(s) { return s ~ /^[ \t]*\[.*\][ \t]*$/ }
        function hdr_is(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s == "[" sec "]" }
        function active(s) { return s ~ ("^[ \t]*" key "[ \t]*=") }
        function commented(s) { return s ~ ("^[ \t]*#[ \t]*" key "[ \t]*=") }
        FNR == NR {
            if (is_header($0)) insec = hdr_is($0)
            else if (insec && active($0)) has_active = 1
            next
        }
        FNR == 1 { insec = 0 }
        {
            if (is_header($0)) {
                if (insec && !done) { print key "=" val; done = 1 }
                insec = hdr_is($0)
                if (insec) seen = 1
                print; next
            }
            if (insec && !done) {
                if (active($0) || (!has_active && commented($0))) { print key "=" val; done = 1; next }
            }
            print
        }
        END {
            if (insec && !done) { print key "=" val; done = 1 }
            if (!seen) { print ""; print "[" sec "]"; print key "=" val }
        }
    ' "$1" "$1"
}

# Rewrite a root-owned file from a temp file, only when it differs. Backs up once. Returns 0 if it changed.
root_replace() { # tmpfile dest mode
    local tmp=$1 dest=$2 mode=$3
    if sudo test -f "$dest" && sudo cmp -s "$tmp" "$dest"; then return 1; fi
    if sudo test -f "$dest" && ! sudo test -e "$dest.piden-bak"; then sudo cp -p "$dest" "$dest.piden-bak"; fi
    sudo install -o root -g root -m "$mode" "$tmp" "$dest.piden-new"
    sudo mv -f "$dest.piden-new" "$dest"
    return 0
}

# Own marked block in /boot/firmware/config.txt (the overclock block belongs to piden-root, not to this).
# cfgtxt_block NAME [LINE...]   no lines = remove the block. Returns 0 if the file changed.
cfgtxt_block() {
    local name=$1 file=$BOOT/config.txt tmp rc=1
    shift
    if ! sudo test -f "$file"; then warn "$file not found"; return 1; fi
    if sudo grep -q $'\r' "$file"; then warn "$file has CRLF line endings; not editing it"; return 1; fi
    tmp=$(mktemp)
    sudo cat "$file" | awk -v b="# >>> piden $name" -v e="# <<< piden $name" '$0 == b { s = 1; next } $0 == e { s = 0; next } !s' >"$tmp"
    if [ $# -gt 0 ]; then
        { printf '# >>> piden %s\n[all]\n' "$name"; printf '%s\n' "$@"; printf '# <<< piden %s\n' "$name"; } >>"$tmp"
    fi
    if root_replace "$tmp" "$file" 0755; then rc=0; fi
    rm -f "$tmp"
    return $rc
}

# ------------------------------------------------------------------------------------------------
# full install steps
# ------------------------------------------------------------------------------------------------

step_apt() {
    local missing=() opt=() p
    mapfile -t missing < <(missing_packages)
    # optional ones: only those missing and available (needs the package lists, which may be stale; skip silently)
    for p in "${APT_OPTIONAL[@]}"; do
        if ! pkg_installed "$p" && pkg_candidate "$p"; then opt+=("$p"); fi
    done
    if [ ${#missing[@]} -eq 0 ] && [ ${#opt[@]} -eq 0 ]; then
        say "packages: everything is installed"
        return 0
    fi
    say "packages: installing ${missing[*]} ${opt[*]}"
    sudo apt-get update
    # the candidate check above may have run on stale lists; recompute the optional ones now
    opt=()
    for p in "${APT_OPTIONAL[@]}"; do
        if ! pkg_installed "$p" && pkg_candidate "$p"; then opt+=("$p"); fi
    done
    sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${missing[@]}" "${opt[@]}"
}

step_groups() {
    local g have added=()
    have=" $(id -nG "$USER_NAME") "
    for g in "${GROUPS_WANTED[@]}"; do
        getent group "$g" >/dev/null || continue
        case $have in *" $g "*) continue ;; esac
        sudo usermod -aG "$g" "$USER_NAME"
        added+=("$g")
    done
    if [ ${#added[@]} -gt 0 ]; then say "groups: added $USER_NAME to ${added[*]}"; else say "groups: already a member of all that exist"; fi
}

step_build() {
    say "build: make -C $REPO"
    make -C "$REPO" || die "the build failed (see above). Fix it, then run install.sh again."
    [ -x "$REPO/bin/piden-ui" ] || die "make finished but $REPO/bin/piden-ui does not exist"
}

step_root_parts() {
    local tmp
    say "root helper, sudoers, systemd units, udev rule"
    for f in piden-root piden.service.in piden-web.service.in 70-piden.rules; do
        [ -f "$REPO/system/$f" ] || die "$REPO/system/$f is missing"
    done
    tmp=$(mktemp)
    printf '# Written by PiDen install.sh. piden-root reads this to know who may update the system files.\nuser=%s\nuid=%s\nhome=%s\nrepo=%s\n' \
        "$USER_NAME" "$USER_ID" "$HOME_DIR" "$REPO" >"$tmp"
    sudo install -o root -g root -m 0644 "$tmp" "$CONF"
    rm -f "$tmp"
    sudo install -o root -g root -m 0755 "$REPO/system/piden-root" "$HELPER"
    # the helper validates the templates and writes units, udev rule and sudoers file (visudo -cf inside)
    sudo "$HELPER" self-update-system "$REPO" | sed 's/^/    /'
    if [ -f /etc/sudoers.d/010_pi-nopasswd ]; then
        note "note: this Raspberry Pi OS already gives '$USER_NAME' passwordless sudo for everything (010_pi-nopasswd),"
        note "so the narrow rule in $SUDOERS only matters if you remove that file."
    fi
}

step_bluetooth() {
    local conf=/etc/bluetooth/main.conf tmp tmp2 changed=0
    say "bluetooth"
    if [ ! -f "$conf" ]; then warn "$conf not found (bluez missing?)"; return 0; fi
    tmp=$(mktemp)
    tmp2=$(mktemp)
    cp "$conf" "$tmp"
    ini_set "$tmp" Policy AutoEnable true >"$tmp2"; cp "$tmp2" "$tmp"
    ini_set "$tmp" General FastConnectable true >"$tmp2"; cp "$tmp2" "$tmp"
    ini_set "$tmp" General JustWorksRepairing always >"$tmp2"; cp "$tmp2" "$tmp"
    if root_replace "$tmp" "$conf" 0644; then changed=1; note "updated $conf (original kept once as $conf.piden-bak)"; else note "$conf already set"; fi
    rm -f "$tmp" "$tmp2"
    sudo systemctl enable bluetooth.service >/dev/null 2>&1 || warn "could not enable bluetooth.service"
    if [ "$changed" = 1 ]; then sudo systemctl restart bluetooth.service || warn "could not restart bluetooth.service"
    else sudo systemctl start bluetooth.service 2>/dev/null || true; fi
    # Only Bluetooth: Wi-Fi is soft-blocked until a regulatory country is set (Imager / raspi-config), leave it.
    if command -v rfkill >/dev/null 2>&1; then sudo rfkill unblock bluetooth || true; fi
}

step_display() {
    local cfg=$BOOT/config.txt
    say "display: checking $cfg"
    if ! sudo test -f "$cfg"; then warn "$cfg not found"; return 0; fi
    if sudo grep -Eq '^[[:space:]]*dtoverlay=vc4-kms-v3d' "$cfg"; then
        note "dtoverlay=vc4-kms-v3d is active"
    elif sudo grep -Eq '^[[:space:]]*dtoverlay=vc4-fkms-v3d' "$cfg"; then
        warn "dtoverlay=vc4-fkms-v3d (fake KMS) is active. PiDen needs the full KMS driver; replace it with dtoverlay=vc4-kms-v3d in $cfg and reboot."
    else
        note "dtoverlay=vc4-kms-v3d is not active; adding it"
        cfgtxt_block display "dtoverlay=vc4-kms-v3d" || true
        warn "reboot once so the graphics driver loads"
    fi
}

step_swap() {
    local conf=/etc/systemd/zram-generator.conf tmp
    if [ "$NO_SWAP" = 1 ]; then say "swap: skipped (--no-swap)"; return 0; fi
    if [ -n "$(swapon --noheadings --show=NAME 2>/dev/null)" ]; then
        say "swap: the system already has swap ($(swapon --noheadings --show=NAME,SIZE | tr -s ' ' | paste -sd ',' -)); leaving it"
        return 0
    fi
    if pkg_installed rpi-swap; then
        say "swap: rpi-swap is installed but no swap is active; respecting that choice (see: swapon --show, /etc/rpi/swap.conf.d/)"
        return 0
    fi
    say "swap: none active; setting up compressed RAM swap (zram) of half the RAM"
    if ! pkg_installed systemd-zram-generator; then
        if pkg_candidate systemd-zram-generator || { sudo apt-get update && pkg_candidate systemd-zram-generator; }; then
            sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends systemd-zram-generator
        else
            warn "systemd-zram-generator is not available; no swap set up"
            return 0
        fi
    fi
    tmp=$(mktemp)
    printf '# Written by PiDen install.sh\n[zram0]\nzram-size = ram / 2\nswap-priority = 100\n' >"$tmp"
    if root_replace "$tmp" "$conf" 0644; then note "wrote $conf"; fi
    rm -f "$tmp"
    sudo systemctl daemon-reload
    sudo systemctl start systemd-zram-setup@zram0.service 2>/dev/null || warn "zram swap will start at the next boot"
}

step_services() {
    say "services: enabling and starting"
    sudo systemctl daemon-reload
    sudo systemctl enable "${UNITS[@]}"
    sudo systemctl restart --no-block piden-web.service
    sudo systemctl restart --no-block piden.service
}

# --- quiet boot -----------------------------------------------------------------------------------

QUIET_TOKENS=(quiet loglevel=3 logo.nologo vt.global_cursor_default=0)

do_quiet_boot() {
    local cmd=$BOOT/cmdline.txt line tmp t added=()
    need_sudo
    sudo test -f "$cmd" || die "$cmd not found"
    line=$(sudo cat "$cmd" | tr '\n' ' ' | sed 's/[[:space:]]*$//')
    for t in "${QUIET_TOKENS[@]}"; do
        case " $line " in *" $t "*) ;; *) line="$line $t"; added+=("$t") ;; esac
    done
    tmp=$(mktemp)
    printf '%s\n' "$line" >"$tmp"
    if root_replace "$tmp" "$cmd" 0755; then say "cmdline.txt: added ${added[*]} (original kept once as cmdline.txt.piden-bak)"; else say "cmdline.txt already quiet"; fi
    rm -f "$tmp"
    if [ ${#added[@]} -gt 0 ]; then
        sudo mkdir -p "$STATE_DIR"
        printf '%s\n' "${added[@]}" | sudo tee -a "$STATE_DIR/quiet-added" >/dev/null
    fi
    if cfgtxt_block quiet "disable_splash=1"; then say "config.txt: disable_splash=1 (rainbow splash off)"; fi
    note "takes effect at the next reboot; undo with: $REPO/install.sh --undo-quiet-boot"
}

do_undo_quiet_boot() {
    local cmd=$BOOT/cmdline.txt line tmp t out=()
    need_sudo
    sudo test -f "$cmd" || die "$cmd not found"
    if sudo test -f "$STATE_DIR/quiet-added"; then
        line=$(sudo cat "$cmd" | tr '\n' ' ')
        for t in $line; do
            if sudo grep -qxF -- "$t" "$STATE_DIR/quiet-added"; then continue; fi
            out+=("$t")
        done
        tmp=$(mktemp)
        printf '%s\n' "${out[*]}" >"$tmp"
        if root_replace "$tmp" "$cmd" 0755; then say "cmdline.txt: removed the words PiDen added"; fi
        rm -f "$tmp"
        sudo rm -f "$STATE_DIR/quiet-added"
    else
        note "no record of words added to cmdline.txt; leaving it alone"
    fi
    if cfgtxt_block quiet; then say "config.txt: quiet block removed"; fi
    note "takes effect at the next reboot"
}

# ------------------------------------------------------------------------------------------------
# other modes
# ------------------------------------------------------------------------------------------------

do_post_update() {
    local missing=()
    [ -f "$CONF" ] || die "PiDen is not installed on this system yet; run $REPO/install.sh"
    [ -x "$HELPER" ] || die "$HELPER is missing; run $REPO/install.sh"
    mapfile -t missing < <(missing_packages)
    if [ ${#missing[@]} -gt 0 ]; then
        warn "this version needs packages that are not installed: ${missing[*]}"
        warn "run '$REPO/install.sh' from a terminal (it can ask for your password) to install them"
    fi
    say "post-update: refreshing system files through piden-root"
    sudo -n "$HELPER" self-update-system "$REPO" </dev/null || die "piden-root self-update-system failed"
}

do_uninstall() {
    local u
    need_sudo
    say "uninstall"
    if [ -x "$HELPER" ]; then sudo "$HELPER" oc stock >/dev/null 2>&1 || true; fi
    for u in "${UNITS[@]}"; do
        sudo systemctl disable --now "$u" 2>/dev/null || true
        sudo rm -f "/etc/systemd/system/$u"
    done
    sudo rm -f "$UDEV_RULE" "$SUDOERS" "$HELPER" "$CONF"
    sudo systemctl daemon-reload
    sudo udevadm control --reload 2>/dev/null || true
    say "removed: piden.service, piden-web.service, $UDEV_RULE, $SUDOERS, $HELPER, $CONF"
    note "the overclock block was removed from $BOOT/config.txt (a reboot applies it)"
    note "kept: your settings in $HOME_DIR/.config/piden and ROMs, saves, game programs in $HOME_DIR/.local/share/piden"
    note "kept: this checkout $REPO (delete it yourself), installed apt packages, Bluetooth settings"
    note "      (original: /etc/bluetooth/main.conf.piden-bak), zram swap, group memberships, quiet boot (--undo-quiet-boot)"
    note "getty on tty1 returns at the next boot (or: sudo systemctl start getty@tty1)"
}

do_status() {
    local u ok g
    echo "PiDen status"
    echo "  repository:   $REPO"
    echo "  user:         $USER_NAME (uid $USER_ID)"
    if [ -f "$CONF" ]; then echo "  $CONF:  present ($(grep -E '^repo=' "$CONF" | head -n1))"; else echo "  $CONF:  MISSING"; fi
    [ -x "$HELPER" ] && echo "  helper:       $HELPER ($(cmp -s "$REPO/system/piden-root" "$HELPER" && echo 'same as the repository' || echo 'DIFFERS from the repository: run install.sh'))" || echo "  helper:       MISSING"
    [ -f "$SUDOERS" ] && echo "  sudoers:      $SUDOERS present" || echo "  sudoers:      MISSING"
    [ -f "$UDEV_RULE" ] && echo "  udev rule:    present" || echo "  udev rule:    MISSING"
    [ -x "$REPO/bin/piden-ui" ] && echo "  bin/piden-ui: built" || echo "  bin/piden-ui: NOT BUILT (run make)"
    for u in "${UNITS[@]}"; do
        echo "  $u: $(systemctl is-enabled "$u" 2>/dev/null || echo 'not installed'), $(systemctl is-active "$u" 2>/dev/null || echo inactive)"
    done
    ok=""
    for g in "${GROUPS_WANTED[@]}"; do getent group "$g" >/dev/null && id -nG "$USER_NAME" | tr ' ' '\n' | grep -qx "$g" && ok="$ok $g"; done
    echo "  groups:      $ok"
    echo "  bluetooth:    $(systemctl is-active bluetooth.service 2>/dev/null || true)"
    echo "  swap:         $(swapon --noheadings --show=NAME,SIZE 2>/dev/null | tr -s ' ' | paste -sd ',' - || true)"
    if [ -f "$BOOT/config.txt" ]; then
        echo "  vc4 overlay:  $(grep -Ec '^[[:space:]]*dtoverlay=vc4-kms-v3d' "$BOOT/config.txt" || true) active line(s) in config.txt"
        echo "  overclock:    $(sudo -n "$HELPER" oc-get 2>/dev/null || echo 'unknown (needs the helper and sudo)')"
    fi
    echo "  address:      $(web_address)"
}

# ------------------------------------------------------------------------------------------------
# main
# ------------------------------------------------------------------------------------------------

case $MODE in
    status) do_status; exit 0 ;;
    post-update) do_post_update; exit 0 ;;
    uninstall) do_uninstall; exit 0 ;;
    quiet-boot) do_quiet_boot; exit 0 ;;
    undo-quiet-boot) do_undo_quiet_boot; exit 0 ;;
esac

check_system
need_sudo
step_apt
step_groups
step_build
step_root_parts
step_bluetooth
step_display
step_swap
step_services

echo
say "done"
ip=$(ip_address)
url=$(web_address)
echo "    IP address:   ${ip:-none yet (connect to Wi-Fi from the menu or with nmtui)}"
echo "    Web remote:   ${url:-http://<address of the Pi>/}   (port 8080 if port 80 is taken; http://$(hostname).local/ with mDNS)"
echo "    ROMs:         copy them to $HOME_DIR/.local/share/piden/roms, or upload them on the web page"
echo "    Menu:         starts on the screen now and at every boot. If you ran this on the Pi's own"
echo "                  keyboard (tty1) the screen switches to the menu in a moment."
echo "    Group changes (video, input, ...) apply to new logins; the services already have them."
echo "    Optional:     $REPO/install.sh --quiet-boot    hide boot text and the rainbow splash"
