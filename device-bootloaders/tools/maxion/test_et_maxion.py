"""Offline tests: python3 -B -m unittest discover -s device-bootloaders/tools/maxion"""
import contextlib
import importlib.machinery
import importlib.util
import io
import os
from pathlib import Path
import stat
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock


loader = importlib.machinery.SourceFileLoader("et_maxion", str(Path(__file__).with_name("et-maxion")))
mx = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
loader.exec_module(mx)


class MappingTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.bus = self.root / "bus/pci/devices"
        self.bus.mkdir(parents=True)
        self.misc = self.root / "class/misc/et0_mgmt"
        self.misc.mkdir(parents=True)
        (self.misc / "dev").write_text("10:193\n")

    def function(self, bdf, num=None, device=mx.ET_SOC1, vendor=mx.ET_VENDOR):
        real = self.root / "devices" / bdf
        real.mkdir(parents=True)
        (real / "device").write_text(device + "\n")
        (real / "vendor").write_text(vendor + "\n")
        if num is not None:
            (real / "devnum").write_text(str(num) + "\n")
        pci = self.bus / bdf
        pci.symlink_to(real)
        return pci

    def test_virtual_misc_with_reversed_pci_order(self):
        self.function("0000:00:01.0", 1)
        right = self.function("0000:01:00.0", 0)
        self.function("0000:02:00.0", 0, device="0x9038")
        self.function("0000:03:00.0", 0, vendor="0x1234")
        self.assertEqual(mx.pci_dev(0, self.root), right)

    def test_matching_parent_with_or_without_devnum(self):
        right = self.function("0000:01:00.0")
        (self.misc / "device").symlink_to(right.resolve())
        self.assertEqual(mx.pci_dev(0, self.root), right)
        (right / "devnum").write_text("0")
        self.assertEqual(mx.pci_dev(0, self.root), right)

    def test_parent_mismatch_dangling_or_wrong_type(self):
        right = self.function("0000:02:00.0", 1)
        parent = self.misc / "device"
        parent.symlink_to(right.resolve())
        with self.assertRaises(ValueError):
            mx.pci_dev(0, self.root)
        parent.unlink()
        parent.symlink_to(self.misc / "nonexistent")
        with self.assertRaises(FileNotFoundError):
            mx.pci_dev(0, self.root)
        parent.unlink()
        parent.symlink_to(self.function("0000:03:00.0", 0, device="0x9999"))
        with self.assertRaises(ValueError):
            mx.pci_dev(0, self.root)

    def test_no_singleton_guess_or_ambiguous_match(self):
        a = self.function("0000:03:00.0")
        with self.assertRaises(ValueError):
            mx.pci_dev(0, self.root)
        (a / "devnum").write_text("0")
        b = self.function("0000:04:00.0", 0)
        with self.assertRaises(ValueError):
            mx.pci_dev(0, self.root)
        (self.misc / "device").symlink_to(b.resolve())
        with self.assertRaises(ValueError):
            mx.pci_dev(0, self.root)

    def test_opened_node_identity(self):
        mx.check_mgmt_node(SimpleNamespace(st_mode=stat.S_IFCHR, st_rdev=os.makedev(10, 193)), 0, self.root)
        for mode, minor in [(stat.S_IFCHR, 192), (stat.S_IFREG, 193)]:
            with self.assertRaises(ValueError):
                mx.check_mgmt_node(SimpleNamespace(st_mode=mode, st_rdev=os.makedev(10, minor)), 0, self.root)


class ToolBase(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.image = Path(tmp.name) / "firmware"
        self.image.write_bytes(b"trusted payload")
        self.rsp = dict(raw=bytes(mx.STATUS_SIZE), status=0, lat_us=1)
        self.dev = self.patch(mx, "Dev")
        self.bar = self.patch(mx, "Bar0")
        self.req = self.dev.return_value.__enter__.return_value.request
        self.req.return_value = self.rsp
        self.wr = self.bar.return_value.__enter__.return_value.write
        self.wr.return_value = (0.01, 0.02)
        self.sleep = self.patch(mx.time, "sleep")

    def patch(self, obj, attr):
        p = mock.patch.object(obj, attr)
        self.addCleanup(p.stop)
        return p.start()

    def cli(self, *args):
        with mock.patch.object(sys, "argv", ["et-maxion", *args]), \
                contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()) as output:
            mx.main()
        return output.getvalue()



class ToolTests(ToolBase):
    def test_invalid_cli_fails_before_io(self):
        for args in [("start",), ("start", "--entry", "0"), ("boot", str(self.image), "--entry", "0"),
                     ("start", "--entry", "-1"), ("start", "--entry", "1", "--wait", "61"),
                     ("start", "--entry", "1", "--probe", "1"), ("start", "--entry", "1", "--harts", "16"),
                     ("wake", "--harts", "1")]:
            with self.subTest(args=args), self.assertRaises(SystemExit):
                self.cli(*args)
        self.dev.assert_not_called()
        self.bar.assert_not_called()

    def test_invalid_plan_before_io(self):
        with self.assertRaises(ValueError):
            self.cli("boot", str(self.image), f"{self.image}@{mx.DEFAULT_LOAD + 1}")
        with self.assertRaises(ValueError):
            self.cli("write", f"{self.image}@{mx.BAR0_DEV_BASE + mx.BAR0_DEV_SIZE - 1}")
        self.dev.assert_not_called()
        self.bar.assert_not_called()

    def test_boot(self):
        order = mock.Mock()
        order.attach_mock(self.req, "request")
        order.attach_mock(self.wr, "write")
        order.attach_mock(self.sleep, "sleep")
        text = self.cli("boot", str(self.image), "--wait", "2.5")
        self.assertEqual(order.mock_calls, [
            mock.call.request(mx.OP_STOP),
            mock.call.write(mx.DEFAULT_LOAD, self.image.read_bytes(), verify=True),
            mock.call.request(mx.OP_START, hartmask=1, entry=mx.DEFAULT_LOAD, dtb=0),
            mock.call.sleep(2.5),
            mock.call.request(mx.OP_STATUS)])
        self.assertIn("payload boot not verified", text)
        self.assertNotIn("amoadd", text)

    def test_mapping_and_stop_failures_block_writes(self):
        self.bar.side_effect = ValueError("unmapped")
        with self.assertRaises(ValueError):
            self.cli("boot", str(self.image))
        self.req.assert_not_called()
        self.bar.side_effect = None
        self.req.side_effect = RuntimeError("cache eviction failed")
        with self.assertRaises(RuntimeError):
            self.cli("write", f"{self.image}@{mx.DEFAULT_LOAD}")
        self.req.assert_called_once_with(mx.OP_STOP)
        self.wr.assert_not_called()

    def test_failed_readback_does_not_start(self):
        self.wr.side_effect = SystemExit("verify failed")
        with self.assertRaises(SystemExit):
            self.cli("boot", str(self.image))
        self.req.assert_called_once_with(mx.OP_STOP)

    def test_request_layout(self):
        msg = mx.encode_request(7, mx.OP_START, hartmask=0x5, entry=0x8004200000, dtb=0x8004300000)
        self.assertEqual(len(msg), 32)
        self.assertEqual(struct.unpack("<HHHH", msg[:8]), (32, 7, 75, 0))
        self.assertEqual(struct.unpack_from("<QQBB", msg, 8), (0x8004200000, 0x8004300000, mx.OP_START, 5))
        self.assertEqual(msg[26:], bytes(6))

    def test_response_framing_and_decode(self):
        payload = bytearray(mx.STATUS_SIZE)
        struct.pack_into("<IIQQQ", payload, 0, 0xf1, 1, 77, mx.DEFAULT_LOAD, 0x5)
        mb = 32
        struct.pack_into("<4I", payload, mb, 4, 2, 4, 2)
        struct.pack_into("<IIQQQ", payload, mb + 0x10, 1, 2, 5, 0x10123, 0xdead)
        struct.pack_into("<6Q", payload, mb + 0x30, 0x6f, 1234, 0x800000000014112d, 0x5e5, 2, 1)
        struct.pack_into("<I", payload, mb + 0x7c, 0x7a6d0003)
        packet = struct.pack("<HHHHQi4x", 16 + mx.STATUS_SIZE, 7, 75, 0, 42, 0) + payload
        r = mx.parse_response(packet, 7)
        self.assertEqual(r["lat_us"], 42)
        d = mx.decode(r["raw"])
        self.assertEqual((d["rm_max_warm"], d["mtime"], d["entry"], d["hartmask"]), (0xf1, 77, mx.DEFAULT_LOAD, 5))
        self.assertEqual([mx.STAGE[s] for s in d["stage"]], ["handoff", "running", "handoff", "running"])
        self.assertEqual(d["trap"], dict(count=1, hart=2, cause=5, epc=0x10123, tval=0xdead))
        self.assertEqual((d["probe"], d["mtime_boot"], d["misa"], d["mimpid"]), (0x6f, 1234, 0x800000000014112d, 1))
        self.assertEqual(d["payload"][7], 0x7a6d0003)
        self.assertIsNone(mx.parse_response(packet, 8))
        with self.assertRaises(ValueError):
            mx.parse_response(packet[:-1], 7)

    def test_error_status_is_named(self):
        packet = struct.pack("<HHHHQi4x", 16 + mx.STATUS_SIZE, 7, 75, 0, 42, -17001) + bytes(mx.STATUS_SIZE)
        with self.assertRaisesRegex(RuntimeError, "-17001 .*ERROR_MAXION_NOT_CLOCKED"):
            mx.parse_response(packet, 7)
        packet = struct.pack("<HHHHQi4x", 16 + mx.STATUS_SIZE, 7, 75, 0, 42, -12345) + bytes(mx.STATUS_SIZE)
        with self.assertRaisesRegex(RuntimeError, r"status -12345 \(latency"):
            mx.parse_response(packet, 7)



def make_elf(segments, entry, etype=2, machine=243, elfclass=2):
    """A minimal ELF64: segments = [(vaddr, paddr, file bytes, memsz)]."""
    phoff, n = 64, len(segments)
    off = phoff + 56 * n
    ph, body = b"", b""
    for vaddr, paddr, data, memsz in segments:
        ph += struct.pack("<IIQQQQQQ", 1, 5, off + len(body), vaddr, paddr, len(data), memsz, 8)
        body += data
    ident = b"\x7fELF" + bytes([elfclass, 1, 1]) + bytes(9)
    eh = struct.pack("<16sHHIQQQIHHHHHH", ident, etype, machine, 1, entry, phoff, 0, 0, 64, 56, n, 0, 0, 0)
    return eh + ph + body


class ElfTests(ToolBase):
    def elf(self, name, *args, **kw):
        p = self.image.with_name(name)
        p.write_bytes(make_elf(*args, **kw))
        return p

    def test_exec_segments_bss_and_entry(self):
        base = mx.DEFAULT_LOAD
        # vmlinux style: virtual addresses differ from physical ones; the entry is mapped through its segment
        f = self.elf("k.elf", [(0xffffffff80000000, base, b"text", 4), (0xffffffff80001000, base + 0x1000, b"dd", 8)],
                     entry=0xffffffff80000002)
        plan, entry = mx.plan_images([str(f)], mx.DEFAULT_LOAD)
        self.assertEqual(plan, [("k.elf PT_LOAD[0]", base, b"text"), ("k.elf PT_LOAD[1]", base + 0x1000, b"dd" + bytes(6))])
        self.assertEqual(entry, base + 2)

    def test_exec_refuses_another_address(self):
        f = self.elf("k.elf", [(mx.DEFAULT_LOAD, mx.DEFAULT_LOAD, b"x", 1)], entry=mx.DEFAULT_LOAD)
        self.assertEqual(mx.plan_images([f"{f}@{mx.DEFAULT_LOAD}"])[1], mx.DEFAULT_LOAD)     # its own address is fine
        with self.assertRaisesRegex(ValueError, "relocation"):
            mx.plan_images([f"{f}@{mx.DEFAULT_LOAD + 0x1000}"])

    def test_dyn_placement(self):
        f = self.elf("sbi.elf", [(0, 0, b"abcd", 4), (0x40000, 0x40000, b"ef", 0x100)], entry=0, etype=3)
        plan, entry = mx.plan_images([str(f)], mx.DEFAULT_LOAD)                      # boot: default address
        self.assertEqual([(a, len(b)) for _, a, b in plan], [(mx.DEFAULT_LOAD, 4), (mx.DEFAULT_LOAD + 0x40000, 0x100)])
        self.assertEqual(entry, mx.DEFAULT_LOAD)
        plan, entry = mx.plan_images([f"{f}@0x8100000000"])                          # slid to @ADDR
        self.assertEqual((plan[1][1], entry), (0x8100040000, 0x8100000000))
        with self.assertRaisesRegex(ValueError, "give sbi.elf@ADDR"):                  # write: no default
            mx.plan_images([str(f)])
        g = self.elf("linked.elf", [(mx.DEFAULT_LOAD, mx.DEFAULT_LOAD, b"z", 1)], entry=mx.DEFAULT_LOAD, etype=3)
        self.assertEqual(mx.plan_images([str(g)])[0][0][1], mx.DEFAULT_LOAD)          # as linked when inside BAR0

    def test_bad_elves(self):
        seg = [(mx.DEFAULT_LOAD, mx.DEFAULT_LOAD, b"x", 1)]
        for kw, msg in ((dict(machine=62), "not RISC-V"), (dict(elfclass=1), "64-bit"), (dict(etype=1), "ET_EXEC")):
            with self.subTest(kw=kw), self.assertRaisesRegex(ValueError, msg):
                mx.plan_images([str(self.elf("bad.elf", seg, mx.DEFAULT_LOAD, **kw))])
        with self.assertRaisesRegex(ValueError, "exceeds"):
            mx.plan_images([str(self.elf("bad.elf", [(mx.DEFAULT_LOAD, mx.DEFAULT_LOAD, b"xy", 1)], mx.DEFAULT_LOAD))])
        with self.assertRaisesRegex(ValueError, "outside BAR0"):
            mx.plan_images([str(self.elf("low.elf", [(0x1000, 0x1000, b"x", 1)], 0x1000))])
        f = self.elf("k.elf", [(mx.DEFAULT_LOAD, mx.DEFAULT_LOAD, b"x", 0x2000)], mx.DEFAULT_LOAD)
        with self.assertRaisesRegex(ValueError, "overlapping"):                       # BSS counts for overlap
            mx.plan_images([str(f), f"{self.image}@{mx.DEFAULT_LOAD + 0x1000}"])

    def test_boot_elf_writes_segments_then_starts_at_its_entry(self):
        base = mx.DEFAULT_LOAD
        f = self.elf("p.elf", [(base, base, b"code", 4), (base + 0x10000, base + 0x10000, b"", 16)], entry=base + 4)
        order = mock.Mock()
        order.attach_mock(self.req, "request")
        order.attach_mock(self.wr, "write")
        text = self.cli("boot", str(f), f"{self.image}@{base + 0x20000}", "--dtb", hex(base + 0x20000))
        self.assertEqual(order.mock_calls, [
            mock.call.request(mx.OP_STOP),
            mock.call.write(base, b"code", verify=True),
            mock.call.write(base + 0x10000, bytes(16), verify=True),
            mock.call.write(base + 0x20000, self.image.read_bytes(), verify=True),
            mock.call.request(mx.OP_START, hartmask=1, entry=base + 4, dtb=base + 0x20000),
            mock.call.request(mx.OP_STATUS)])
        self.assertIn("p.elf: ELF fixed (ET_EXEC), 2 segment(s), entry 0x8004200004", text)
        self.assertIn("wrote p.elf PT_LOAD[1]: 16 bytes", text)

if __name__ == "__main__":
    unittest.main()
