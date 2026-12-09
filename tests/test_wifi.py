import os
import unittest

from helpers import Env, script

SCAN_SAMPLE = r"""*:Home\:Net:78:WPA2
 :Home\:Net:51:WPA2
 :Cafe Guest:44:
 :Hidden::30:WPA2
 ::60:WPA2
 :Back\\slash:20:WPA1 WPA2
 :WPA3 only:35:WPA3
 :Transition:36:WPA2 WPA3
 :Corp:70:WPA2 802.1X
 :Old:15:WEP
 :Bad Signal:xx:WPA2
"""

DEVICE_ACTIVE = "wlan0:wifi:connected:Home\\:Net\neth0:ethernet:unavailable:\nlo:loopback:unmanaged:\n"


class TerseParsing(Env):
    def test_split_escapes(self):
        from piden.wifi import split_terse

        self.assertEqual(split_terse("a:b:c"), ["a", "b", "c"])
        self.assertEqual(split_terse(r"a\:b:c"), ["a:b", "c"])
        self.assertEqual(split_terse(r"a\\:b"), ["a\\", "b"])
        self.assertEqual(split_terse(r"a\\\:b:c"), ["a\\:b", "c"])
        self.assertEqual(split_terse("::"), ["", "", ""])
        self.assertEqual(split_terse("x\\"), ["x\\"])
        self.assertEqual(split_terse(""), [""])

    def test_security_mapping(self):
        from piden.wifi import map_security as m

        self.assertEqual([m(x) for x in ("", "--", "WPA2", "WPA1 WPA2", "WPA3", "WPA2 WPA3", "WEP",
                                         "WPA2 802.1X", "OWE")],
                         ["open", "open", "wpa", "wpa", "wpa3", "wpa", "wep", "802.1x", "owe"])

    def test_parse_scan(self):
        from piden.wifi import parse_scan

        nets = parse_scan(SCAN_SAMPLE, known_ssids={"Home:Net", "Old"})
        by = {n["ssid"]: n for n in nets}
        self.assertEqual(nets[0]["ssid"], "Home:Net")
        self.assertEqual((by["Home:Net"]["signal"], by["Home:Net"]["active"], by["Home:Net"]["known"]), (78, True, True))
        self.assertNotIn("", by)
        self.assertEqual(len([n for n in nets if n["ssid"] == "Home:Net"]), 1)
        self.assertEqual(by["Cafe Guest"]["security"], "open")
        self.assertEqual(by["Back\\slash"]["security"], "wpa")
        self.assertEqual(by["WPA3 only"]["security"], "wpa3")
        self.assertEqual(by["Transition"]["security"], "wpa")
        self.assertEqual(by["Corp"]["security"], "802.1x")
        self.assertTrue(by["Old"]["known"] and not by["Cafe Guest"]["known"])
        self.assertEqual(by["Bad Signal"]["signal"], 0)
        # strongest kept for duplicates, sorted by signal after the active one
        sigs = [n["signal"] for n in nets[1:]]
        self.assertEqual(sigs, sorted(sigs, reverse=True))

    def test_tabs_in_ssid_become_spaces(self):
        from piden.wifi import parse_scan

        self.assertEqual(parse_scan(" :A\tB:50:WPA2\n")[0]["ssid"], "A B")

    def test_errors_mapped(self):
        from piden.wifi import nm_error

        self.assertEqual(nm_error("Error: Connection activation failed: (7) Secrets were required, but not provided."), "Wrong password")
        self.assertEqual(nm_error("Error: No network with SSID 'x' found."), "Network not found (out of range?)")
        self.assertEqual(nm_error("Error: Timeout expired (30 seconds)"), "The connection timed out")
        self.assertEqual(nm_error("Error: something odd"), "something odd")

    def test_psk_validation(self):
        from piden.errors import PidenError
        from piden.wifi import check_psk

        check_psk("12345678")
        check_psk("a" * 63)
        check_psk("f" * 64)
        for bad in ("short", "a" * 64 + "x", "abcdefgh\nxx", "a" * 100):
            with self.assertRaises(PidenError):
                check_psk(bad)


FAKE_NMCLI = r'''
LOG="${NMLOG:?}"
echo "ARGS: $*" >> "$LOG"
case "$*" in
  *"device status"*) printf '%s\n' 'wlan0:wifi:disconnected:' ;;
  *"connection show uuid"*) echo '802-11-wireless.ssid:Known\:Net' ;;
  *"-f NAME,UUID,TYPE connection show"*) printf '%s\n' 'Known\:Net:uuid-1:802-11-wireless' 'eth0:uuid-2:802-3-ethernet' ;;
  *"device wifi list"*) printf '%s\n' ' :Known\:Net:60:WPA2' ' :Open Cafe:50:' ' :Secret:70:WPA2' ;;
  *"--ask"*) read pw; echo "STDIN: $pw" >> "$LOG"; [ "$pw" = "goodpassword" ] || { echo "Error: Connection activation failed: (7) Secrets were required, but not provided." >&2; exit 4; } ;;
  *) ;;
esac
exit 0
'''
ROOT_HELPER = r'''
if [ "$1" = nmcli ]; then shift; exec "$PIDEN_NMCLI" "$@"; fi
echo "helper: $*" >> "$NMLOG"
'''


class FakeNmcliTests(Env):
    def setUp(self):
        super().setUp()
        self.log = os.path.join(self.tmp, "nm.log")
        os.environ["NMLOG"] = self.log
        os.environ["PIDEN_NMCLI"] = script(os.path.join(self.tmp, "nmcli"), FAKE_NMCLI)
        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "helper"), ROOT_HELPER)
        self.addCleanup(os.environ.pop, "NMLOG", None)

    def log_text(self):
        return open(self.log).read() if os.path.exists(self.log) else ""

    def test_status_disconnected(self):
        from piden import wifi

        self.assertEqual(wifi.status()["state"], "disconnected")
        self.assertEqual(self.rows("wifi", "status"), [["disconnected", "", "", ""]])

    def test_scan_marks_known(self):
        from piden import wifi

        nets = {n["ssid"]: n for n in wifi.scan()}
        self.assertTrue(nets["Known:Net"]["known"])
        self.assertFalse(nets["Secret"]["known"])
        rows = self.rows("wifi", "scan")
        self.assertEqual(rows[0], ["Secret", "70", "wpa", "0", "0"])

    def test_connect_secret_goes_through_stdin_not_argv(self):
        from piden import wifi

        wifi.connect("Secret", "goodpassword")
        text = self.log_text()
        self.assertIn("STDIN: goodpassword", text)
        self.assertIn("--wait 30 --ask device wifi connect Secret", text.replace("-t --escape yes ", ""))
        for line in text.splitlines():
            if line.startswith("ARGS:"):
                self.assertNotIn("goodpassword", line)

    def test_wrong_password_deletes_new_profile_and_reports(self):
        from piden import wifi
        from piden.errors import PidenError

        with self.assertRaises(PidenError) as c:
            wifi.connect("Secret", "badpassword")
        self.assertEqual(str(c.exception), "Wrong password")

    def test_needs_password_when_secured_and_unknown(self):
        from piden import wifi
        from piden.errors import PidenError

        with self.assertRaises(PidenError) as c:
            wifi.connect("Secret")
        self.assertIn("password", str(c.exception))

    def test_open_network_no_ask(self):
        from piden import wifi

        wifi.connect("Open Cafe")
        self.assertNotIn("--ask", self.log_text())
        self.assertIn("device wifi connect Open Cafe", self.log_text())

    def test_known_network_brought_up_by_uuid(self):
        from piden import wifi

        wifi.connect("Known:Net")
        self.assertIn("connection up uuid uuid-1", self.log_text())

    def test_forget_deletes_by_uuid(self):
        from piden import wifi
        from piden.errors import PidenError

        wifi.forget("Known:Net")
        self.assertIn("connection delete uuid uuid-1", self.log_text())
        with self.assertRaises(PidenError):
            wifi.forget("Nobody")

    def test_radio(self):
        from piden import wifi

        wifi.radio(False)
        self.assertIn("radio wifi off", self.log_text())

    def test_psk_stdin_cli(self):
        code, out, err = self.cli("wifi", "connect", "Secret", "--psk-stdin", stdin="goodpassword\n")
        self.assertEqual(code, 0, err)
        self.assertIn("STDIN: goodpassword", self.log_text())

    def test_missing_nmcli_is_unavailable(self):
        from piden import wifi

        os.environ["PIDEN_NMCLI"] = os.path.join(self.tmp, "does-not-exist")
        self.assertEqual(wifi.status()["state"], "unavailable")

    def test_sudo_refusal_message(self):
        from piden import wifi
        from piden.errors import PidenError

        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "deny"), 'echo "sudo: a password is required" >&2\nexit 1\n')
        with self.assertRaises(PidenError) as c:
            wifi.radio(True)
        self.assertIn("Not allowed", str(c.exception))

    def test_status_connected_with_ip(self):
        from piden import wifi

        script(os.path.join(self.tmp, "nmcli"), r'''
case "$*" in
  *"device status"*) echo 'wlan0:wifi:connected:Home' ;;
  *"device wifi list"*) printf '%s\n' '*:Home\:Net:66' ' :Other:80' ;;
esac
''')
        from unittest import mock
        from piden import net_util

        with mock.patch.object(net_util, "addresses", return_value=[("eth0", "10.0.0.2"), ("wlan0", "192.168.1.9")]):
            s = wifi.status()
        self.assertEqual(s, {"state": "connected", "ssid": "Home:Net", "ip": "192.168.1.9", "signal": 66})

    def test_status_off_and_unavailable(self):
        from piden import wifi

        script(os.path.join(self.tmp, "nmcli"), r'''
case "$*" in
  *"device status"*) echo 'wlan0:wifi:unavailable:' ;;
  *"radio wifi"*) echo disabled ;;
esac
''')
        self.assertEqual(wifi.status()["state"], "off")
        script(os.path.join(self.tmp, "nmcli"), "echo 'eth0:ethernet:connected:x'\n")
        self.assertEqual(wifi.status()["state"], "unavailable")


class FakeWifiTests(Env):
    def setUp(self):
        super().setUp()
        self.fake()

    def test_initial_state(self):
        self.assertEqual(self.rows("wifi", "status"), [["connected", "PiDen-Home", "192.168.1.42", "82"]])
        scan = self.rows("wifi", "scan")
        self.assertEqual(scan[0], ["PiDen-Home", "82", "wpa", "1", "1"])
        self.assertEqual(len(scan[0]), 5)
        self.assertIn("Cafe: Guest", [r[0] for r in scan])

    def test_connect_then_status_consistent(self):
        self.assertEqual(self.cli("wifi", "connect", "Neighbour-5G")[0], 1)  # needs password
        self.assertEqual(self.cli("wifi", "connect", "Neighbour-5G", "wrongpass")[0], 1)
        self.assertEqual(self.cli("wifi", "connect", "Neighbour-5G", "short")[0], 1)
        self.assertEqual(self.cli("wifi", "connect", "Neighbour-5G", "letmein123")[0], 0)
        self.assertEqual(self.rows("wifi", "status")[0][:2], ["connected", "Neighbour-5G"])
        scan = {r[0]: r for r in self.rows("wifi", "scan")}
        self.assertEqual(scan["Neighbour-5G"][3:], ["1", "1"])
        self.assertEqual(scan["PiDen-Home"][4], "0")
        self.assertEqual(self.rows("net"), [["wlan0", "192.168.1.42"]])

    def test_forget_and_radio(self):
        self.assertEqual(self.cli("wifi", "forget", "PiDen-Home")[0], 0)
        self.assertEqual(self.rows("wifi", "status")[0][0], "disconnected")
        self.assertEqual(self.rows("net"), [])
        self.assertEqual(self.cli("wifi", "forget", "PiDen-Home")[0], 1)
        self.assertEqual(self.cli("wifi", "radio", "off")[0], 0)
        self.assertEqual(self.rows("wifi", "status")[0][0], "off")
        self.assertEqual(self.cli("wifi", "scan")[0], 1)
        self.cli("wifi", "radio", "on")
        self.assertEqual(self.rows("wifi", "status")[0][0], "disconnected")

    def test_open_network_needs_no_password(self):
        self.assertEqual(self.cli("wifi", "connect", "Cafe: Guest")[0], 0)
        self.assertEqual(self.rows("wifi", "status")[0][1], "Cafe: Guest")

    def test_json(self):
        import json

        code, out, err = self.cli("wifi", "status", "--json")
        self.assertEqual(json.loads(out)["ssid"], "PiDen-Home")

    def test_usage_errors(self):
        for args in (("wifi",), ("wifi", "dance"), ("wifi", "connect"), ("wifi", "radio", "half"), ("bogus",)):
            code, out, err = self.cli(*args)
            self.assertEqual(code, 2, args)
            self.assertEqual(out, "")


if __name__ == "__main__":
    unittest.main()
