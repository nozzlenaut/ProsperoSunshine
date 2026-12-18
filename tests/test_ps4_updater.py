# SPDX-License-Identifier: GPL-3.0-only
"""Test the updater without a PS4 or Internet access."""
import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from urllib.error import HTTPError

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import ps4_updater as up

COMMIT = "a" * 40
ELF = b"\x7fELF\x02\x01\x01" + bytes(11) + b"\x3e\x00" + bytes(44)
SUMS = (hashlib.sha256(ELF).hexdigest() + "  " + up.ELF_NAME + "\n").encode()


def release(n=16, attempt=1, **changes):
    return {
        "tag_name": f"ps4-14.02-build-{n}-{attempt}",
        "target_commitish": COMMIT, "prerelease": True, "draft": False,
        "assets": [{"name": name, "state": "uploaded", "size": len(data)}
                   for name, data in [(up.ELF_NAME, ELF), ("SHA256SUMS", SUMS)]],
        **changes,
    }


class ReleaseTests(unittest.TestCase):
    def test_selects_highest_build_attempt(self):
        releases = [release(99, draft=True), release(15), release(16), release(16, 2),
                    release(100, tag_name="ps5-v1.0"), release(101, prerelease=False)]
        chosen, _ = up.select_release(releases)
        self.assertEqual(chosen["tag_name"], "ps4-14.02-build-16-2")

    def test_previous_build_can_be_selected(self):
        chosen, _ = up.select_release([release(16), release(17), release(16, 2)], 16)
        self.assertEqual(chosen["tag_name"], "ps4-14.02-build-16-2")
        with self.assertRaisesRegex(up.UpdateError, "build #15"):
            up.select_release([release(16)], 15)

    def test_incomplete_release_rejected(self):
        partial = release(17)
        partial["assets"][0]["state"] = "new"
        chosen, _ = up.select_release([partial, release(16)])
        self.assertEqual(chosen["tag_name"], "ps4-14.02-build-16-1")

    def test_no_release_error(self):
        with self.assertRaises(up.UpdateError):
            up.select_release([release(target_commitish="main")])

    def test_valid_elf_and_checksum(self):
        up.verify_elf(ELF, SUMS)

    def test_corrupt_payload_rejected(self):
        with self.assertRaises(up.UpdateError):
            up.verify_elf(ELF + b"x", SUMS)

    def test_wrong_file_rejected_even_with_matching_digest(self):
        data = b"not an ELF file" * 10
        sums = (hashlib.sha256(data).hexdigest() + "  " + up.ELF_NAME).encode()
        with self.assertRaises(up.UpdateError):
            up.verify_elf(data, sums)

    def test_asset_length_and_digest(self):
        rel, assets = up.select_release([release()])
        with patch.object(up, "read_limited", return_value=ELF[:-1]):
            with self.assertRaises(up.UpdateError):
                up.download_asset(rel, assets, up.ELF_NAME, up.MAX_ELF)
        assets[up.ELF_NAME]["digest"] = "sha256:" + "0"*64
        with patch.object(up, "read_limited", return_value=ELF):
            with self.assertRaises(up.UpdateError):
                up.download_asset(rel, assets, up.ELF_NAME, up.MAX_ELF)

    def test_only_private_ip(self):
        self.assertEqual(up.console_ip(" 192.168.1.100 "), "192.168.1.100")
        for invalid in ["8.8.8.8", "127.0.0.1", "example.com", "http://192.168.1.100"]:
            with self.assertRaises(up.UpdateError):
                up.console_ip(invalid)


class PortTests(unittest.TestCase):
    def test_refused_is_closed_timeout_is_unknown(self):
        with patch.object(up.socket, "create_connection", side_effect=ConnectionRefusedError):
            self.assertIs(up.port_open("192.168.1.100", 47990), False)
        with patch.object(up.socket, "create_connection", side_effect=TimeoutError):
            self.assertIsNone(up.port_open("192.168.1.100", 47984))

    def test_unknown_is_never_closed_without_confirmation(self):
        self.assertFalse(up.stopped_ports((None, False, False)))
        self.assertTrue(up.stopped_ports((None, False, False), allow_unknown=True))
        self.assertFalse(up.stopped_ports((None, True, False), allow_unknown=True))

    def test_port_report_identifies_timeout(self):
        self.assertEqual(up.describe_ports((None, False, True)),
                         "PS4 ports: 47984: timed out, 47989: refused, 47990: open")

    def test_build_id_verifies_start_with_filtered_stream_ports(self):
        with patch.object(up, "host_ports", return_value=(None, True, True)), \
             patch.object(up, "status", return_value={"commit": COMMIT[:8]}):
            self.assertTrue(up.wait_started("192.168.1.100", COMMIT))


class LifecycleTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.addCleanup(patch.stopall)
        patch.object(up.Path, "home", return_value=Path(self.tmp.name)).start()
        patch.object(up, "latest_release", return_value=up.select_release([release()])).start()
        self.fetch = patch.object(up, "download_asset", side_effect=lambda r, a, n, l:
                                 SUMS if n == "SHA256SUMS" else ELF).start()
        self.send = patch.object(up, "send_payload").start()
        self.stop = patch.object(up, "wait_stopped").start()
        self.start = patch.object(up, "wait_started", return_value=True).start()
        self.ports = patch.object(up, "host_ports", return_value=(True, True, True)).start()
        self.api = patch.object(up, "api", side_effect=lambda h, p, m="GET":
                                {"commit":"b"*8} if p == "status" else
                                [] if p == "pairings" else {"ok": True}).start()
        self.log = []

    def test_verified_download_before_stop_and_send(self):
        events = []
        self.fetch.side_effect = lambda r, a, n, l: (events.append(n) or
                                                    (SUMS if n == "SHA256SUMS" else ELF))
        self.stop.side_effect = lambda h, **kw: events.append("stopped")
        self.send.side_effect = lambda h, d: events.append("sent")
        up.update("192.168.1.100", self.log.append)
        self.assertEqual(events, ["SHA256SUMS", up.ELF_NAME, "stopped", "sent"])
        self.api.assert_any_call("192.168.1.100", "quit", "POST")
        self.start.assert_called_once_with("192.168.1.100", COMMIT)

    def test_bad_checksum_does_not_stop_or_send(self):
        self.fetch.side_effect = [SUMS, ELF + b"x"]
        with self.assertRaises(up.UpdateError):
            up.update("192.168.1.100", self.log.append)
        self.stop.assert_not_called()
        self.send.assert_not_called()
        self.assertNotIn(unittest.mock.call("192.168.1.100", "quit", "POST"), self.api.call_args_list)

    def test_already_updated(self):
        self.api.side_effect = None
        self.api.return_value = {"commit": COMMIT[:8]}
        up.update("192.168.1.100", self.log.append)
        self.fetch.assert_not_called()
        self.send.assert_not_called()

    def test_console_only_pairing_fails_safely(self):
        self.ports.return_value = (True, True, False)
        with self.assertRaisesRegex(up.UpdateError, "console-only"):
            up.update("192.168.1.100", self.log.append)
        self.send.assert_not_called()

    def test_stopped_host_can_be_started(self):
        self.ports.return_value = (False, False, False)
        up.update("192.168.1.100", self.log.append)
        self.api.assert_not_called()
        self.send.assert_called_once_with("192.168.1.100", ELF)

    def test_old_build_without_status_supported(self):
        self.api.side_effect = [HTTPError("", 404, "", {}, None), [], {"ok": True}]
        up.update("192.168.1.100", self.log.append)
        self.send.assert_called_once()

    def test_stop_failure_never_sends(self):
        self.stop.side_effect = up.UpdateError("old host still running")
        with self.assertRaises(up.UpdateError):
            up.update("192.168.1.100", self.log.append)
        self.send.assert_not_called()


    def test_filtered_ports_require_confirmation_before_send(self):
        self.ports.return_value = (None, False, False)
        with self.assertRaisesRegex(up.UpdateError, "could not be confirmed"):
            up.update("192.168.1.100", self.log.append)
        self.send.assert_not_called()

    def test_filter_with_local_stop_confirmation_can_start(self):
        self.ports.return_value = (None, False, False)
        up.update("192.168.1.100", self.log.append, confirm_stopped=lambda: True)
        self.stop.assert_called_once_with("192.168.1.100", allow_unknown=True)
        self.send.assert_called_once_with("192.168.1.100", ELF)

    def test_any_open_port_blocks_manual_override_when_pairing_unreachable(self):
        self.ports.return_value = (None, True, False)
        with self.assertRaises(up.UpdateError):
            up.update("192.168.1.100", self.log.append, confirm_stopped=lambda: True)
        self.send.assert_not_called()

    def test_acknowledged_quit_can_tolerate_filtered_ports(self):
        self.ports.return_value = (None, True, True)
        up.update("192.168.1.100", self.log.append)
        self.stop.assert_called_once_with("192.168.1.100", allow_unknown=True)
        self.send.assert_called_once_with("192.168.1.100", ELF)

    def test_newest_build_recognized_even_with_filtered_port(self):
        self.ports.return_value = (None, True, True)
        self.api.side_effect = None
        self.api.return_value = {"commit": COMMIT[:8]}
        up.update("192.168.1.100", self.log.append)
        self.send.assert_not_called()
        self.fetch.assert_not_called()


    def test_force_restart_reloads_current_build(self):
        self.api.side_effect = lambda h, p, m="GET": (
            {"commit": COMMIT[:8]} if p == "status" else [] if p == "pairings" else {"ok": True})
        up.update("192.168.1.100", self.log.append, force_restart=True)
        self.api.assert_any_call("192.168.1.100", "quit", "POST")
        self.send.assert_called_once_with("192.168.1.100", ELF)


if __name__ == "__main__":
    unittest.main()
