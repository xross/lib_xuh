"""examples/app_xuh_bt on a board with a Realtek RTL8761BU USB Bluetooth adapter
(such as the ASUS USB-BT500) in its USB host port.

Skipped unless --adapter-id names the board's XTAG. Configure the example
first, with the firmware files if they are to be loaded (see the example's
CMakeLists.txt); --bt-build-dir names that build directory.
"""
import re

import pytest

from pathlib import Path

EXAMPLE_XE = Path(__file__).parents[1] / "examples/app_xuh_bt/bin/app_xuh_bt.xe"


class BtExampleTester:
    """Checks the example's report of the adapter, its address and the scan."""

    def __init__(self, firmware):
        self.required = [
            r"^USB device 0b05:190e, full speed, \d+ interface\(s\)$",
            r"^HCI version 0x[0-9a-f]{2} revision 0x[0-9a-f]{4}, ",
            r"^BD_ADDR ([0-9a-f]{2}:){5}[0-9a-f]{2}$",
            r"^ACL loopback: \d+ bytes sent and received back on handle 0x[0-9a-f]{3}$",
            r"^LE scan: \d+ device\(s\), \d+ report\(s\)$",
            r"^Done$",
        ]
        if firmware:
            self.required.append(r"^Realtek RTL8761B: ROM version \d+, .*bytes of firmware "
                                 r"0x[0-9a-f]{8} loaded in \d+ commands$")
        else:
            self.required.append(r"^No firmware supplied")
        self.forbidden = [r"failed", r"^Not a", r"^Bluetooth open", r"truncated", r"overflow"]

    def run(self, lines):
        ok = True
        for pattern in self.required:
            if not any(re.search(pattern, line) for line in lines):
                print(f"Missing output: {pattern}")
                ok = False
        for line in lines:
            if any(re.search(pattern, line) for pattern in self.forbidden):
                print(f"Unexpected output: {line}")
                ok = False
        return ok


def test_bt_example_on_hardware(request, adapter_id):
    """Enumerate the adapter at full speed, load its firmware, read its address, loop ACL
    data back through the controller and scan."""
    import Pyxrun  # Needs the XTC Tools environment

    build_dir = request.config.getoption("--bt-build-dir").resolve()
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        pytest.fail(f"Configure examples/app_xuh_bt first: missing {cache}")
    firmware = re.search(r"^XUH_BT_FIRMWARE:FILEPATH=(.+)$", cache.read_text(), re.MULTILINE)
    Pyxrun.build(EXAMPLE_XE, build_dir=build_dir)
    assert Pyxrun.run(EXAMPLE_XE, BtExampleTester(bool(firmware)), adapter_id=adapter_id,
                      timeout=120, until=re.compile(r"^Done$"))
