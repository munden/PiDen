import os
import time
import unittest

from helpers import Env, script

INFO_DS = """Device E4:17:D8:12:34:56 (public)
\tName: Wireless Controller
\tAlias: Wireless Controller
\tClass: 0x00002508
\tIcon: input-gaming
\tPaired: yes
\tBonded: yes
\tTrusted: yes
\tBlocked: no
\tConnected: yes
\tLegacyPairing: no
\tUUID: Human Interface Device... (00001124-0000-1000-8000-00805f9b34fb)
\tModalias: usb:v054Cp09CCd0100
"""
INFO_XBOX_LE = """Device 98:B6:E9:AA:BB:01 (random)
\tName: Pro Controller
\tAppearance: 0x03c4
\tPaired: no
\tConnected: no
"""
INFO_SPEAKER = """Device 00:1A:7D:DA:71:13 (public)
\tName: JBL Flip 5
\tAlias: JBL Flip 5
\tClass: 0x00240414
\tIcon: audio-card
\tPaired: yes
\tConnected: no
"""
SHOW = """Controller B8:27:EB:00:00:01 (public)
\tName: piden
\tPowered: yes
\tDiscoverable: no
\tPairable: yes
\tDiscovering: no
"""
SCAN_OUT = """\x1b[0;92m[NEW]\x1b[0m Device 98:B6:E9:AA:BB:01 Pro Controller\r
[CHG] Device 98:B6:E9:AA:BB:01 RSSI: 0xffffffc4 (-60)
[NEW] Device 11:22:33:44:55:66 11-22-33-44-55-66
[CHG] Device 11:22:33:44:55:66 Name: Late Name
[NEW] Device AA:AA:AA:AA:AA:AA Gone Soon
[DEL] Device AA:AA:AA:AA:AA:AA Gone Soon
[bluetooth]# [CHG] Device 00:1A:7D:DA:71:13 RSSI: -70
"""


class ParseTests(Env):
    def test_parse_devices(self):
        from piden.bt import parse_devices

        t = "Device E4:17:D8:12:34:56 Wireless Controller\nDevice 00:1A:7D:DA:71:13 JBL Flip 5\nfoo\n"
        self.assertEqual(parse_devices(t), [("E4:17:D8:12:34:56", "Wireless Controller"), ("00:1A:7D:DA:71:13", "JBL Flip 5")])

    def test_parse_info_and_show(self):
        from piden.bt import parse_info, parse_show

        i = parse_info(INFO_DS)
        self.assertEqual((i["mac"], i["Icon"], i["Paired"], i["Class"]), ("E4:17:D8:12:34:56", "input-gaming", "yes", "0x00002508"))
        self.assertEqual(len(i["UUIDs"]), 1)
        self.assertEqual(parse_show(SHOW)["Powered"], "yes")

    def test_scan_events(self):
        from piden.bt import parse_scan_events

        ev = parse_scan_events(SCAN_OUT)
        self.assertEqual(ev["98:B6:E9:AA:BB:01"], "Pro Controller")
        self.assertEqual(ev["11:22:33:44:55:66"], "Late Name")
        self.assertNotIn("AA:AA:AA:AA:AA:AA", ev)
        self.assertIn("00:1A:7D:DA:71:13", ev)

    def test_classify(self):
        from piden.bt import classify, parse_info

        self.assertEqual(classify(parse_info(INFO_DS)), "gamepad")
        self.assertEqual(classify(parse_info(INFO_XBOX_LE)), "gamepad")  # appearance
        self.assertEqual(classify(parse_info(INFO_SPEAKER)), "audio")
        self.assertEqual(classify({"Class": "0x002508"}), "gamepad")
        self.assertEqual(classify({"Class": "0x000540"}), "other")  # keyboard
        self.assertEqual(classify({"Icon": "input-keyboard"}, "Controller Keyboard"), "other")
        self.assertEqual(classify({"Class": "0x240404"}), "audio")
        for name in ("Wireless Controller", "DualSense Wireless Controller", "Xbox Wireless Controller",
                     "Pro Controller", "8BitDo SN30 Pro", "Joy-Con (L)"):
            self.assertEqual(classify({}, name), "gamepad", name)
        self.assertEqual(classify({}, "My Headphones"), "audio")
        self.assertEqual(classify({}, "Mystery"), "other")

    def test_error_text(self):
        from piden.bt import bt_error

        self.assertIn("pairing mode", bt_error("Failed to pair: org.bluez.Error.AuthenticationFailed"))
        self.assertIn("switched on", bt_error("Failed to connect: org.bluez.Error.ConnectionAttemptFailed"))
        self.assertIn("not found", bt_error("Device 00:11:22:33:44:55 not available"))
        self.assertIn("adapter", bt_error("No default controller available"))

    def test_mac_validation(self):
        from piden import bt
        from piden.errors import PidenError

        for bad in ("", "zz:zz:zz:zz:zz:zz", "aa:bb:cc:dd:ee", "aa:bb:cc:dd:ee:ff;rm", "--help"):
            with self.assertRaises(PidenError):
                bt.connect(bad)


FAKE_CTL = r'''
LOG="${BTLOG:?}"
if [ "$1" = "--timeout" ]; then T=$2; shift 2; fi
if [ $# -eq 0 ]; then
  # interactive session
  while read cmd arg; do
    echo "SESSION: $cmd $arg" >> "$LOG"
    case "$cmd" in
      scan) [ "$arg" = on ] && echo "[NEW] Device 98:B6:E9:AA:BB:01 Pro Controller" ;;
      pair) echo "Attempting to pair with $arg"; echo "[CHG] Device $arg Paired: yes"; echo "Pairing successful"; touch "$BTSTATE.paired" ;;
      trust) echo "[CHG] Device $arg Trusted: yes"; echo "Changing $arg trust succeeded" ;;
      connect) if [ -n "$BTFAILCONNECT" ]; then echo "Failed to connect: org.bluez.Error.Failed"; else echo "Connection successful"; touch "$BTSTATE.connected"; fi ;;
      quit|exit) exit 0 ;;
    esac
  done
  exit 0
fi
echo "ONESHOT: $T $*" >> "$LOG"
case "$1" in
  show) cat "$BTSHOW" ;;
  devices) if [ "$2" = Paired ]; then echo "Device E4:17:D8:12:34:56 Wireless Controller"; echo "Device 00:1A:7D:DA:71:13 JBL Flip 5"; else cat "$BTDEVS"; fi ;;
  info)
    case "$2" in
      E4:17:D8:12:34:56) cat "$BTDIR/ds" ;;
      00:1A:7D:DA:71:13) cat "$BTDIR/spk" ;;
      98:B6:E9:AA:BB:01)
        if [ -e "$BTSTATE.paired" ]; then
          printf 'Device 98:B6:E9:AA:BB:01 (random)\n\tName: Pro Controller\n\tIcon: input-gaming\n\tPaired: yes\n\tConnected: %s\n' "$([ -e "$BTSTATE.connected" ] && echo yes || echo no)"
        else cat "$BTDIR/xbox"; fi ;;
      11:22:33:44:55:66) printf 'Device 11:22:33:44:55:66 (public)\n\tName: 11-22-33-44-55-66\n\tPaired: no\n' ;;
      *) echo "Device $2 not available" ;;
    esac ;;
  scan) if [ "$2" = on ]; then cat "$BTSCAN"; echo "Discovery started"; fi ;;
  connect) echo "Attempting to connect to $2"; echo "Connection successful" ;;
  remove) echo "Device has been removed" ;;
  power) echo "Changing power $2 succeeded" ;;
esac
exit 0
'''


class FakeBluetoothctlTests(Env):
    def setUp(self):
        super().setUp()
        d = self.tmp + "/bt"
        os.makedirs(d)
        for n, t in (("ds", INFO_DS), ("spk", INFO_SPEAKER), ("xbox", INFO_XBOX_LE)):
            self.write(f"{d}/{n}", t)
        self.write(d + "/show", SHOW)
        self.write(d + "/scan", SCAN_OUT)
        self.write(d + "/devs", "Device 98:B6:E9:AA:BB:01 Pro Controller\n")
        env = {"BTLOG": d + "/log", "BTDIR": d, "BTSHOW": d + "/show", "BTSCAN": d + "/scan",
               "BTDEVS": d + "/devs", "BTSTATE": d + "/state",
               "PIDEN_BLUETOOTHCTL": script(d + "/bluetoothctl", FAKE_CTL)}
        os.environ.update(env)
        for k in env:
            self.addCleanup(os.environ.pop, k, None)
        self.d = d

    def log(self):
        return open(self.d + "/log").read() if os.path.exists(self.d + "/log") else ""

    def test_status(self):
        self.assertEqual(self.rows("bt", "status"), [["1", "0"]])

    def test_devices(self):
        rows = self.rows("bt", "devices")
        self.assertEqual(rows[0], ["E4:17:D8:12:34:56", "Wireless Controller", "1", "1", "gamepad"])
        self.assertEqual(rows[1], ["00:1A:7D:DA:71:13", "JBL Flip 5", "1", "0", "audio"])

    def test_scan_lists_unpaired_named_gamepads_first(self):
        rows = self.rows("bt", "scan", "5")
        self.assertIn("ONESHOT: 5 scan on", self.log())
        macs = [r[0] for r in rows]
        self.assertEqual(macs, ["98:B6:E9:AA:BB:01"])  # paired speaker, unnamed + DEL'd ones are not shown
        self.assertEqual(rows[0], ["98:B6:E9:AA:BB:01", "Pro Controller", "0", "0", "gamepad"])

    def test_scan_time_clamped(self):
        self.cli("bt", "scan", "500")
        self.assertIn("ONESHOT: 60 scan on", self.log())

    def test_pair_pair_trust_connect(self):
        code, out, err = self.cli("bt", "pair", "98:B6:E9:AA:BB:01")
        self.assertEqual(code, 0, err)
        log = self.log()
        order = [log.index(x) for x in ("SESSION: agent NoInputNoOutput", "SESSION: default-agent",
                                         "SESSION: pair 98:B6:E9:AA:BB:01", "SESSION: trust 98:B6:E9:AA:BB:01",
                                         "SESSION: connect 98:B6:E9:AA:BB:01")]
        self.assertEqual(order, sorted(order))

    def test_pair_connect_failure_is_readable(self):
        os.environ["BTFAILCONNECT"] = "1"
        self.addCleanup(os.environ.pop, "BTFAILCONNECT", None)
        code, out, err = self.cli("bt", "pair", "98:B6:E9:AA:BB:01")
        self.assertEqual(code, 1)
        self.assertTrue(err.startswith("Paired, but could not connect"), err)

    def test_pair_unknown_device_times_out_quickly_when_not_cached(self):
        from piden import bt

        t = time.time()
        orig = bt._Session.expect

        def quick(self, pats, timeout):
            return orig(self, pats, min(timeout, 1))

        bt._Session.expect = quick
        try:
            code, out, err = self.cli("bt", "pair", "00:11:22:33:44:55")
        finally:
            bt._Session.expect = orig
        self.assertEqual(code, 1)
        self.assertIn("not found", err)
        self.assertLess(time.time() - t, 6)

    def test_connect_remove_power(self):
        self.assertEqual(self.cli("bt", "connect", "E4:17:D8:12:34:56")[0], 0)
        self.assertEqual(self.cli("bt", "remove", "E4:17:D8:12:34:56")[0], 0)
        self.assertEqual(self.cli("bt", "power", "off")[0], 0)
        self.assertIn("power off", self.log())

    def test_no_bluetoothctl(self):
        os.environ["PIDEN_BLUETOOTHCTL"] = self.tmp + "/nothing"
        self.assertEqual(self.rows("bt", "status"), [["0", "0"]])
        self.assertEqual(self.cli("bt", "devices")[0], 1)


class FakeBtModeTests(Env):
    def setUp(self):
        super().setUp()
        self.fake()

    def test_status_and_devices(self):
        self.assertEqual(self.rows("bt", "status"), [["1", "0"]])
        self.assertEqual(self.rows("bt", "devices"), [["E4:17:D8:12:34:56", "Wireless Controller", "1", "1", "gamepad"]])

    def test_scan_takes_quarter_time_and_gamepads_first(self):
        t = time.time()
        rows = self.rows("bt", "scan", "2")
        self.assertTrue(0.4 < time.time() - t < 1.5)
        self.assertEqual([r[4] for r in rows], ["gamepad", "gamepad", "other", "audio"])
        self.assertTrue(all(r[2] == "0" and len(r) == 5 for r in rows))

    def test_pair_then_devices_and_scan_consistent(self):
        self.assertEqual(self.cli("bt", "pair", "98:B6:E9:AA:BB:01")[0], 0)
        macs = [r[0] for r in self.rows("bt", "devices")]
        self.assertIn("98:B6:E9:AA:BB:01", macs)
        self.assertNotIn("98:B6:E9:AA:BB:01", [r[0] for r in self.rows("bt", "scan", "1")])
        self.assertEqual(self.cli("bt", "remove", "98:B6:E9:AA:BB:01")[0], 0)
        self.assertNotIn("98:B6:E9:AA:BB:01", [r[0] for r in self.rows("bt", "devices")])
        self.assertEqual(self.cli("bt", "pair", "00:11:22:33:44:55")[0], 1)

    def test_power(self):
        self.cli("bt", "power", "off")
        self.assertEqual(self.rows("bt", "status"), [["0", "0"]])
        self.assertEqual(self.rows("bt", "devices")[0][3], "0")


if __name__ == "__main__":
    unittest.main()
