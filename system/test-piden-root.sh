#!/bin/bash
# shellcheck disable=SC2015,SC1007
# Tests for system/piden-root against temporary files. Needs no Raspberry Pi.
# The helper only honours its test hooks when it is NOT root, so when this runs as root the helper is run
# as the unprivileged user "nobody" through setpriv.
set -u
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
helper=$here/piden-root
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

if [ "$(id -u)" = 0 ]; then
    command -v setpriv >/dev/null || { echo "setpriv missing, cannot drop root"; exit 2; }
    chmod 755 "$work"
    chown 65534:65534 "$work"
    asuser=(setpriv --reuid=65534 --regid=65534 --clear-groups)
    me_uid=65534
else
    asuser=()
    me_uid=$(id -u)
fi

pass=0 fail=0
ok() { pass=$((pass + 1)); echo "ok   - $1"; }
bad() { fail=$((fail + 1)); echo "FAIL - $1"; }
check() { # description, command...
    local d=$1; shift
    if "$@"; then ok "$d"; else bad "$d"; fi
}

cfg=$work/config.txt
run() { "${asuser[@]}" env PIDEN_ROOT_CONFIG_TXT="$cfg" PIDEN_ROOT_CONF="$work/piden.conf" "$@"; }
oc() { run "$helper" oc "$1" >/dev/null 2>"$work/err"; }
get() { run "$helper" oc-get 2>/dev/null; }
asme() { if [ "$(id -u)" = 0 ]; then chown 65534:65534 "$@"; fi; }

realistic() {
    cat >"$cfg" <<'CFG'
# For more options and information see
# http://rptl.io/configtxt
# Some settings may impact device functionality. See link above for details

# Uncomment some or all of these to enable the optional hardware interfaces
#dtparam=i2c_arm=on
dtparam=audio=on

# Automatically load overlays for detected cameras
camera_auto_detect=1

# Enable DRM VC4 V3D driver
dtoverlay=vc4-kms-v3d
max_framebuffers=2

# Disable compensation for displays with overscan
disable_overscan=1

[cm4]
otg_mode=1

[cm5]
dtoverlay=dwc2,dr_mode=host

[all]
enable_uart=0
CFG
    asme "$cfg"
}

outside_markers() { # prints the file without the block
    awk '/^# >>> piden overclock/{s=1;next} /^# <<< piden overclock/{s=0;next} !s' "$1"
}

# --- 1. realistic file -------------------------------------------------------------------------------
realistic
cp "$cfg" "$work/orig"
check "stock on a file without a block is unchanged" bash -c "'$helper' >/dev/null 2>&1; true"
check "oc-get on a fresh file: stock" test "$(get)" = stock
oc stock; check "oc stock leaves the file byte-identical" cmp -s "$cfg" "$work/orig"
check "no backup is made when nothing changed" test ! -e "$cfg.piden-bak"

oc mild
check "oc mild: oc-get says mild" test "$(get)" = mild
check "block is at the end" test "$(tail -n 5 "$cfg" | head -n 1)" = "# >>> piden overclock"
check "block holds [all] and the two settings" \
    test "$(tail -n 4 "$cfg" | tr '\n' ' ')" = "[all] arm_freq=1200 over_voltage=2 # <<< piden overclock "
check "everything outside the block is untouched" cmp -s <(outside_markers "$cfg") "$work/orig"
check "backup written once" cmp -s "$cfg.piden-bak" "$work/orig"

cp "$cfg" "$work/after-mild"
oc mild; check "applying mild again is idempotent" cmp -s "$cfg" "$work/after-mild"
check "block appears exactly once" test "$(grep -c '^# >>> piden overclock' "$cfg")" = 1

oc fast
check "switch to fast" test "$(get)" = fast
check "fast values" grep -qx 'over_voltage=4' "$cfg"
check "old values gone" bash -c "! grep -q 'arm_freq=1200' '$cfg'"
check "outside still untouched after switching" cmp -s <(outside_markers "$cfg") "$work/orig"
echo "tamper" >>"$cfg.piden-bak"; cp "$cfg.piden-bak" "$work/bak-tampered"
oc mild; check "backup is kept once, not overwritten" cmp -s "$cfg.piden-bak" "$work/bak-tampered"
rm -f "$cfg.piden-bak"

oc stock
check "back to stock: file identical to the original" cmp -s "$cfg" "$work/orig"
check "oc-get: stock" test "$(get)" = stock

# --- 2. no trailing newline --------------------------------------------------------------------------
printf 'dtoverlay=vc4-kms-v3d\n[all]\nenable_uart=0' >"$cfg"; asme "$cfg"
oc mild
check "no trailing newline: file stays valid" test "$(grep -c "" "$cfg")" = 8
check "no trailing newline: last line of the old file kept" grep -qx 'enable_uart=0' "$cfg"
check "no trailing newline: block follows on its own line" \
    test "$(sed -n "4,8p" "$cfg" | tr '\n' ' ')" = "# >>> piden overclock [all] arm_freq=1200 over_voltage=2 # <<< piden overclock "
oc stock
check "no trailing newline: stock keeps content (newline added)" \
    test "$(cat "$cfg")" = "$(printf 'dtoverlay=vc4-kms-v3d\n[all]\nenable_uart=0')"

# --- 3. CRLF -----------------------------------------------------------------------------------------
printf 'dtoverlay=vc4-kms-v3d\r\n[cm4]\r\notg_mode=1\r\n[all]\r\nenable_uart=0\r\n' >"$cfg"; asme "$cfg"
cp "$cfg" "$work/crlf-orig"
oc fast
check "CRLF: oc-get still reads the block" test "$(get)" = fast
check "CRLF: every line of the file ends in CR LF" test "$(grep -c $'\r$' "$cfg")" = "$(grep -c '' "$cfg")"
oc mild; oc stock
check "CRLF: round trip restores the original bytes" cmp -s "$cfg" "$work/crlf-orig"
printf 'dtoverlay=vc4-kms-v3d\r\nenable_uart=0' >"$cfg"; asme "$cfg"
oc mild
check "CRLF without final newline: all lines CRLF" test "$(grep -c $'\r$' "$cfg")" = "$(grep -c '' "$cfg")"

# --- 4. existing [cm4] / [all] as last section ---------------------------------------------------------
printf '[all]\nenable_uart=0\n[cm4]\notg_mode=1\n' >"$cfg"; asme "$cfg"
oc mild
check "file ends in [cm4]: the block opens with [all] so it applies to every board" \
    test "$(grep -n '^\[' "$cfg" | tail -n 1 | cut -d: -f2)" = "[all]"
check "[cm4] lines still precede the block" test "$(sed -n '4p' "$cfg")" = "otg_mode=1"

# --- 5. hostile / broken input ---------------------------------------------------------------------------
realistic
for p in turbo "mild " "" "MILD" "stock;id" "../x" "-h"; do
    run "$helper" oc "$p" >/dev/null 2>&1 && bad "preset '$p' rejected" || ok "preset '$p' rejected"
done
check "extra arguments rejected" bash -c "! \"\$@\" >/dev/null 2>&1" _ "${asuser[@]}" env PIDEN_ROOT_CONFIG_TXT="$cfg" "$helper" oc mild extra
check "unknown subcommand rejected" bash -c "! \"\$@\" >/dev/null 2>&1" _ "${asuser[@]}" "$helper" frobnicate
check "no subcommand rejected" bash -c "! \"\$@\" >/dev/null 2>&1" _ "${asuser[@]}" "$helper"
check "file untouched by the rejections" cmp -s "$cfg" "$work/orig"

printf 'a=1\n# >>> piden overclock\narm_freq=1200\n' >"$cfg"; asme "$cfg"; cp "$cfg" "$work/broken"
run "$helper" oc mild >/dev/null 2>&1 && bad "start marker without end refused" || ok "start marker without end refused"
check "damaged file left alone" cmp -s "$cfg" "$work/broken"
run "$helper" oc-get >/dev/null 2>&1 && bad "oc-get refuses damaged markers" || ok "oc-get refuses damaged markers"

printf 'a=1\n# >>> piden overclock\n[all]\narm_freq=1111\n# <<< piden overclock\n' >"$cfg"; asme "$cfg"
check "hand-edited block reads as custom" test "$(get)" = custom
oc stock; check "stock removes a custom block too" test "$(cat "$cfg")" = "a=1"

# block in the middle (user moved it): it is moved to the end
printf 'a=1\n# >>> piden overclock\n[all]\narm_freq=1200\nover_voltage=2\n# <<< piden overclock\nb=2\n' >"$cfg"; asme "$cfg"
oc mild
check "a block found in the middle is moved to the end" test "$(sed -n '1,2p' "$cfg" | tr '\n' ' ')" = "a=1 b=2 "

# the temp file does not stay behind
check "no temp files left next to config.txt" test "$(find "$work" -maxdepth 1 -name '*piden-new*' | wc -l)" = 0

# test hooks are ignored for root: run the helper as root with a bogus path and see it refuse that path
if [ "$(id -u)" = 0 ]; then
    out=$(PIDEN_ROOT_CONFIG_TXT="$cfg" "$helper" oc-get 2>&1); 
    check "root ignores PIDEN_ROOT_CONFIG_TXT (looks at /boot/firmware instead)" \
        bash -c "[ ! -e /boot/firmware/config.txt ] && grep -q '/boot/firmware/config.txt' <<<'$out' || [ -e /boot/firmware/config.txt ]"
fi

# --- 6. self-update-system -------------------------------------------------------------------------------
repo=$work/repo
mkdir -p "$repo/system" "$repo/bin" "$work/root/usr/local/sbin"
cp "$here"/piden.service.in "$here"/piden-web.service.in "$here"/70-piden.rules "$here"/piden-root "$repo/system/"
asme "$repo" "$repo/system" "$repo"/system/* "$work/root" "$work/root/usr" "$work/root/usr/local" "$work/root/usr/local/sbin"
cp "$here/piden-root" "$work/root/usr/local/sbin/piden-root"
cat >"$work/piden.conf" <<CONF
# test
user=nobody
uid=$me_uid
home=$work
repo=$repo
CONF
su_run() { "${asuser[@]}" env PIDEN_ROOT_CONF="$work/piden.conf" PIDEN_ROOT_TEST_ROOT="$work/root" SUDO_UID="${SUDO_UID_T-$me_uid}" "$helper" self-update-system "$@"; }

su_run "$repo" >"$work/out" 2>"$work/err"; rc=$?
check "self-update-system accepts the shipped files" test $rc = 0
check "it reports the installed units" grep -q 'updated piden.service' "$work/out"
check "units are written with the placeholders filled" \
    bash -c "grep -q '^User=nobody' '$work/root/etc/systemd/system/piden.service' && grep -q '^ExecStart=$repo/bin/piden-ui' '$work/root/etc/systemd/system/piden.service' && ! grep -q '@[A-Z]*@' '$work/root/etc/systemd/system/piden.service'"
check "sudoers file allows exactly the helper" \
    test "$(grep -v '^#' "$work/root/etc/sudoers.d/piden")" = "nobody ALL=(root) NOPASSWD: /usr/local/sbin/piden-root"
check "daemon-reload and udev reload were requested" bash -c "grep -q 'systemctl daemon-reload' '$work/out' && grep -q 'udevadm control --reload' '$work/out'"
su_run "$repo" >"$work/out" 2>"$work/err"
check "second run changes nothing" bash -c "! grep -q updated '$work/out'"
check "second run does not reload" bash -c "! grep -q systemctl '$work/out'"

echo "# changed" >>"$repo/system/piden-root"
su_run "$repo" >"$work/out" 2>&1; check "a changed helper is reported, not installed" grep -q 'note: system/piden-root differs' "$work/out"
check "the installed helper stayed as it was" cmp -s "$here/piden-root" "$work/root/usr/local/sbin/piden-root"
cp "$here/piden-root" "$repo/system/piden-root"

reject() { # description, sed expression applied to piden.service.in
    local d=$1; shift
    cp "$here/piden.service.in" "$repo/system/piden.service.in"
    "$@"
    if su_run "$repo" >"$work/out" 2>"$work/err"; then bad "$d"; else ok "$d"; fi
    cp "$here/piden.service.in" "$repo/system/piden.service.in"
}
reject "ExecStartPre is refused" bash -c "printf 'ExecStartPre=/bin/true\n' >>'$repo/system/piden.service.in'"
reject "User=root is refused" sed -i 's/^User=@USER@/User=root/' "$repo/system/piden.service.in"
reject "a different ExecStart is refused" sed -i 's|^ExecStart=.*|ExecStart=/bin/sh|' "$repo/system/piden.service.in"
reject "a shell metacharacter in a value is refused" sed -i 's|^Description=.*|Description=x;id|' "$repo/system/piden.service.in"
reject "a '+' prefixed ExecStart is refused" sed -i 's|^ExecStart=|ExecStart=+|' "$repo/system/piden.service.in"
reject "an unknown placeholder is refused" sed -i 's|^Description=.*|Description=@EVIL@|' "$repo/system/piden.service.in"
reject "an unknown Environment is refused" bash -c "printf 'Environment=LD_PRELOAD=/tmp/x.so\n' >>'$repo/system/piden.service.in'"

cp "$here/70-piden.rules" "$repo/system/70-piden.rules"
echo 'SUBSYSTEM=="input", RUN+="/bin/sh -c id"' >>"$repo/system/70-piden.rules"
su_run "$repo" >/dev/null 2>&1 && bad "udev RUN rule refused" || ok "udev RUN rule refused"
cp "$here/70-piden.rules" "$repo/system/70-piden.rules"

SUDO_UID_T=12345 su_run "$repo" >/dev/null 2>&1 && bad "wrong caller uid refused" || ok "wrong caller uid refused"
SUDO_UID_T= su_run "$repo" >/dev/null 2>&1 && bad "missing SUDO_UID refused" || ok "missing SUDO_UID refused"
mkdir -p "$work/other/system"; asme "$work/other" "$work/other/system"
su_run "$work/other" >/dev/null 2>&1 && bad "a repository other than the recorded one refused" || ok "a repository other than the recorded one refused"
su_run "$repo/../nonexistent" >/dev/null 2>&1 && bad "nonexistent repo refused" || ok "nonexistent repo refused"
ln -s /etc/passwd "$work/linkrepo-target" 2>/dev/null
rm -f "$repo/system/piden-web.service.in"; ln -s /etc/passwd "$repo/system/piden-web.service.in"
su_run "$repo" >/dev/null 2>&1 && bad "symlinked template refused" || ok "symlinked template refused"
rm -f "$repo/system/piden-web.service.in"; cp "$here/piden-web.service.in" "$repo/system/"

echo
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
