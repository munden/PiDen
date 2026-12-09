import os
import unittest

from helpers import Env, script

IP_OUT = """1: lo    inet 127.0.0.1/8 scope host lo\\       valid_lft forever preferred_lft forever
2: eth0    inet 192.168.0.7/24 brd 192.168.0.255 scope global dynamic eth0\\       valid_lft 86000sec
3: wlan0    inet 192.168.1.23/24 brd 192.168.1.255 scope global dynamic noprefixroute wlan0\\       valid_lft 80000sec
4: docker0    inet 172.17.0.1/16 brd 172.17.255.255 scope global docker0\\       valid_lft forever
5: veth1@if4    inet 10.1.1.1/30 scope global veth1
"""

CONFIG_TXT = """# comment
dtparam=audio=on

[all]
dtoverlay=vc4-kms-v3d
# >>> piden overclock
[all]
arm_freq=1200
over_voltage=2
# <<< piden overclock
"""


class NetTests(Env):
    def test_parse_addr(self):
        from piden.net_util import parse_addr

        self.assertEqual(parse_addr(IP_OUT), [("eth0", "192.168.0.7"), ("wlan0", "192.168.1.23"),
                                              ("docker0", "172.17.0.1"), ("veth1", "10.1.1.1")])

    def test_web_url(self):
        from unittest import mock
        from piden import config, net_util, system

        with mock.patch.object(net_util, "addresses", return_value=net_util.parse_addr(IP_OUT)):
            self.assertEqual(system.web_url(), "http://192.168.0.7")
            config.set("web_port", "8081")
            self.assertEqual(system.web_url(), "http://192.168.0.7:8081")
            self.write(os.path.join(self.run_dir, "web.port"), "8080\n")
            self.assertEqual(system.web_url(), "http://192.168.0.7:8080")
            self.write(os.path.join(self.run_dir, "web.port"), "80\n")
            self.assertEqual(system.web_url(), "http://192.168.0.7")
            self.write(os.path.join(self.run_dir, "web.port"), "junk")
            self.assertEqual(system.web_url(), "http://192.168.0.7:8081")
            config.set("web_enabled", "0")
            self.assertEqual(system.web_url(), "")

    def test_web_url_prefers_real_interfaces_and_skips_link_local(self):
        from unittest import mock
        from piden import net_util, system

        with mock.patch.object(net_util, "addresses", return_value=[("docker0", "172.17.0.1"), ("wlan0", "169.254.3.3")]):
            self.assertEqual(system.web_url(), "")
        with mock.patch.object(net_util, "addresses", return_value=[("docker0", "172.17.0.1"), ("wlan0", "10.0.0.5")]):
            self.assertEqual(system.web_url(), "http://10.0.0.5")

    def test_web_url_without_ip_tool(self):
        from piden import system
        from piden.errors import PidenError
        from unittest import mock

        with mock.patch.object(system, "net", side_effect=PidenError("x")):
            self.assertEqual(system.web_url(), "")


class OverclockTests(Env):
    def setUp(self):
        super().setUp()
        self.cfg = os.path.join(self.tmp, "config.txt")
        os.environ["PIDEN_BOOT_CONFIG"] = self.cfg

    def test_current_preset_parse(self):
        from piden import system

        self.write(self.cfg, CONFIG_TXT)
        self.assertEqual(system.oc_current(), "mild")
        self.write(self.cfg, CONFIG_TXT.replace("1200", "1300").replace("=2", "=4"))
        self.assertEqual(system.oc_current(), "fast")
        self.write(self.cfg, CONFIG_TXT.replace("1200", "1111"))
        self.assertEqual(system.oc_current(), "custom")
        self.write(self.cfg, "dtparam=audio=on\narm_freq=1300\n")  # outside the block: not ours
        self.assertEqual(system.oc_current(), "stock")
        self.write(self.cfg, "# >>> piden overclock\n# <<< piden overclock\n")
        self.assertEqual(system.oc_current(), "stock")
        os.unlink(self.cfg)
        self.assertEqual(system.oc_current(), "stock")

    def test_list(self):
        self.write(self.cfg, CONFIG_TXT)
        rows = self.rows("oc", "list")
        self.assertEqual([r[0] for r in rows], ["stock", "mild", "fast"])
        self.assertEqual([r[3] for r in rows], ["0", "1", "0"])
        self.assertTrue(all(len(r) == 4 for r in rows))
        self.assertIn("Needs good cooling", rows[2][2])
        self.assertIn("unstable", rows[2][2])
        self.assertIn("1.3 GHz", rows[2][1])

    def test_set_calls_helper(self):
        log = os.path.join(self.tmp, "helper.log")
        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "h"), 'echo "$*" >> %s\n' % log)
        self.assertEqual(self.cli("oc", "set", "fast")[0], 0)
        self.assertEqual(open(log).read(), "oc fast\n")
        self.assertEqual(self.cli("oc", "set", "turbo")[0], 1)
        self.assertEqual(open(log).read(), "oc fast\n")

    def test_set_failure_reported(self):
        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "h"), 'echo "piden-root: markers damaged" >&2\nexit 1\n')
        code, out, err = self.cli("oc", "set", "mild")
        self.assertEqual((code, err), (1, "piden-root: markers damaged\n"))

    def test_fake_state(self):
        self.fake()
        self.assertEqual([r[3] for r in self.rows("oc", "list")], ["1", "0", "0"])
        self.cli("oc", "set", "mild")
        self.assertEqual([r[3] for r in self.rows("oc", "list")], ["0", "1", "0"])


class SysTests(Env):
    def test_temp(self):
        from piden import system

        p = self.write(os.path.join(self.tmp, "temp"), "48312\n")
        os.environ["PIDEN_THERMAL"] = p
        self.assertEqual(system.sys_temp(), "48.3")
        self.write(p, "junk")
        from piden.errors import PidenError

        with self.assertRaises(PidenError):
            system.sys_temp()
        self.assertEqual(self.cli("sys", "temp")[0], 1)

    def test_decode_throttled(self):
        from piden.system import decode_throttled

        self.assertEqual(decode_throttled("0x0"), "none")
        self.assertEqual(decode_throttled("0x50005"), "under-voltage now, throttled now, under-voltage happened, throttling happened")

    def test_version_files(self):
        self.write(os.path.join(self.home, "VERSION"), "9.9.9\n")
        code, out, err = self.cli("sys", "version")
        self.assertEqual(out, "9.9.9\n")

    def test_version_with_git_head(self):
        self.write(os.path.join(self.home, "VERSION"), "1.0.0\n")
        os.makedirs(os.path.join(self.home, ".git", "refs", "heads"))
        self.write(os.path.join(self.home, ".git", "HEAD"), "ref: refs/heads/main\n")
        self.write(os.path.join(self.home, ".git", "refs", "heads", "main"), "abcdef0123456789abcdef0123456789abcdef01\n")
        self.assertEqual(self.cli("sys", "version")[1], "1.0.0 (abcdef0)\n")

    def test_info_real_keys(self):
        rows = self.rows("sys", "info")
        keys = [r[0] for r in rows]
        for k in ("version", "model", "os", "kernel", "uptime"):
            self.assertIn(k, keys)
        self.assertTrue(all(len(r) == 2 for r in rows))

    def test_power_commands_use_helper(self):
        log = os.path.join(self.tmp, "h.log")
        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "h"), 'echo "$*" >> %s\n' % log)
        for a in ("reboot", "poweroff", "restart-ui", "restart-web"):
            self.assertEqual(self.cli("sys", a)[0], 0)
        self.assertEqual(open(log).read().split(), ["reboot", "poweroff", "restart-ui", "restart-web"])
        self.assertEqual(self.cli("sys", "explode")[0], 2)

    def test_fake_sys(self):
        self.fake()
        self.assertEqual(self.rows("sys", "temp"), [["48.3"]])
        keys = [r[0] for r in self.rows("sys", "info")]
        self.assertEqual(keys, ["version", "model", "os", "kernel", "memory_total", "memory_free", "throttled", "uptime"])
        for a in ("reboot", "poweroff", "restart-ui"):
            self.assertEqual(self.cli("sys", a), (0, "", ""))


if __name__ == "__main__":
    unittest.main()
