import re
import sys
from pathlib import Path

import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, FS_PER_NS, OUT
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

DATA2, MDATA = 0x87, 0x0f

HEADER = (Path(__file__).parent / "test_hs_iso_hbw/src/cases.h").read_text()


def defined(name):
    """The integers of a definition in cases.h"""
    return [int(n) for n in re.search(rf"#define {name} (.*)", HEADER).group(1).split(",")]


SIZE_THREE, SIZE_TWO, SIZE_ODD = (defined(f"SIZE_{name}")[0] for name in ("THREE", "TWO", "ODD"))
# (bytes in a transaction, transactions in an interval, bytes in each interval)
OUT_CASES = [(SIZE_THREE, 3, defined("OUT_THREE")), (SIZE_TWO, 2, defined("OUT_TWO")),
             (SIZE_ODD, 2, defined("OUT_ODD"))]

# The answers of the device to the IN tokens of each interval: (PID, bytes),
# the same with "bad-crc", or None for no answer. check.c has the results.
IN_THREE = [
    [(DATA0, 0)],
    [(DATA0, 1024)],
    [(DATA1, 1024), (DATA0, 0)],
    [(DATA1, 1024), (DATA0, 1)],
    [(DATA1, 1024), (DATA0, 1024)],
    [(DATA2, 1024), (DATA1, 1024), (DATA0, 3)],
    [(DATA2, 1024), (DATA1, 1024), (DATA0, 1024)],
    [(DATA1, 513), (DATA0, 5)],             # Lengths that are not whole words
    [(DATA2, 3), (DATA1, 2), (DATA0, 1)],
    [(DATA2, 2), (DATA1, 1023), (DATA0, 1022)],
    [(DATA1, 2), (DATA0, 2)],
    [(DATA1, 1024), (DATA1, 4)],            # Protocol errors: the PID is not the next one
    [(DATA2, 1024), (DATA0, 4)],
    [(MDATA, 4)],
    [(DATA2, 8), (DATA2, 8)],
    [(DATA1, 1024), None],                  # No answer
    [(DATA1, 1024), (DATA0, 8, "bad-crc")],
    [(DATA2, 8, "bad-crc")],
    [(DATA2, 1024), (DATA1, 1024), (DATA0, 1024)],
]
IN_TWO = [
    [(DATA2, 8)],                           # One transaction more than the endpoint has
    [(DATA1, SIZE_TWO + 4)],                # More bytes than a transaction of the endpoint has
    [(DATA1, SIZE_TWO), (DATA0, SIZE_TWO + 4)],
    [(DATA1, SIZE_TWO), (DATA0, SIZE_TWO)],
]
FULL = [(DATA2, 1024), (DATA1, 1024), (DATA0, 1024)]

# A host has 88 bit times or more between two of its packets (USB 2.0,
# 7.1.18.2): at the UTMI, the least gap after a SPLIT token. USB gives no
# longest time before the token of the next transaction of an interval. The
# host keeps 2 us for that gap and the token, besides the answer of the
# device (XUH_HS_ISO_NEXT_TICKS), so the gap must be less than that.
TOKEN_GAP_NS = (150, 1500)
# From the end of the data of the device to the next IN token of the interval
IN_GAP_NS = 1500


def pattern(length):
    """The data of pattern() in check.c"""
    return bytes((i * 7 + (i >> 8) * 13 + 3) & 0xff for i in range(length))


def out_packets(length, size, count):
    """The data packets of an OUT interval of `length` bytes. Each transaction
    but the last has the whole words of `size` bytes and the PID MDATA. The
    PID of the last one gives the number of transactions."""
    data, parts = pattern(length), []
    while len(data) > size:
        parts.append(data[:size & ~3])
        data = data[size & ~3:]
    parts.append(data)
    assert len(parts) <= count
    return [(MDATA, part) for part in parts[:-1]] + [((DATA0, DATA1, DATA2)[len(parts) - 1], parts[-1])]


class HighBandwidthDevice(HighSpeedDevice):
    def first_token(self, direction, endpoint):
        """The first token of an interval, in a microframe after the last
        interval of the endpoint. Returns its time after the start of frame."""
        packet = self.next_token()
        assert packet == token(direction, self.address, endpoint), f"Unexpected packet: {packet.hex()}"
        frame = self.tokens[-1][0]
        assert frame > self.frames.get(endpoint, -1), f"Two intervals of endpoint {endpoint} in microframe {frame}"
        self.frames[endpoint] = frame
        return self.tokens[-1][1]

    def next_in_interval(self, direction, endpoint, gaps):
        """The token of the next transaction: the host sends nothing before it"""
        packet = self.receive(timeout_us=10)
        assert packet == token(direction, self.address, endpoint), f"Unexpected packet: {packet.hex()}"
        assert self.tokens[-1][0] == self.frames[endpoint], "An interval in two microframes"
        gaps.append(self.gap / FS_PER_NS)

    def out_interval(self, packets):
        offset = self.first_token(OUT, 2)
        for index, (pid, payload) in enumerate(packets):
            if index:
                self.next_in_interval(OUT, 2, self.out_gaps)
            data = self.receive(timeout_us=10, max_bytes=1027)
            assert data == data_packet(pid, payload), \
                f"OUT transaction {index} of {[len(p) for _, p in packets]}: PID {data[0]:02x}, {len(data) - 3} bytes"
        return offset

    def in_interval(self, answers):
        offset = self.first_token(IN, 4)
        data = pattern(sum(answer[1] for answer in answers if answer))
        for index, answer in enumerate(answers):
            if index:
                self.next_in_interval(IN, 4, self.in_gaps)
            if answer is None:
                continue
            pid, length = answer[:2]
            packet = data_packet(pid, data[:length])
            data = data[length:]
            if answer[2:] == ("bad-crc",):
                packet = packet[:-1] + bytes((packet[-1] ^ 0xff,))
            self.send(packet)
        return offset

    def run(self):
        self.frames = {}        # The microframe of the last interval of each endpoint
        self.out_gaps, self.in_gaps = [], []
        self.attach()
        assert self.next_token() == token(OUT, self.address, 2)
        assert self.receive(timeout_us=10) == data_packet(DATA0, pattern(4))
        self.send(bytes((ACK,)))
        for size, count, lengths in OUT_CASES:
            for length in lengths:
                self.out_interval(out_packets(length, size, count))
        for answers in IN_THREE + IN_TWO:
            self.in_interval(answers)

        for latest, offset in ((defined("TIMED_OUT_LATEST")[0], self.out_interval(out_packets(2 * SIZE_TWO, SIZE_TWO, 2))),
                               (defined("TIMED_IN_LATEST")[0], self.in_interval(FULL))):
            assert abs(offset - latest * 10) < 500, f"Timed interval at {offset:.0f} ns, not {latest * 10}"

        # The intervals that are not timed must start at different times in
        # their microframes, some of them too late for three transactions.
        started = [self.in_interval(FULL) for _ in range(defined("SWEEP")[0])]
        print(f"Intervals that are not timed start at {min(started):.0f} to {max(started):.0f} ns", file=sys.stderr)
        last_start = 125_000 - 3 * 1027 * 1e9 / 60e6 - 3 * 1000
        assert max(started) < last_start, f"Interval at {max(started):.0f} ns cannot complete"
        assert max(started) > 20_000, "No interval started late in a microframe"

        self.check_timing()
        for what, gaps, low, high in (("OUT token after data", self.out_gaps, *TOKEN_GAP_NS),
                                      ("IN token after data", self.in_gaps, 0, IN_GAP_NS)):
            print(f"{what}: {min(gaps):.0f} to {max(gaps):.0f} ns", file=sys.stderr)
            assert low <= min(gaps) and max(gaps) <= high, f"{what}: {min(gaps):.0f} to {max(gaps):.0f} ns"
        print("PASS: ISO tokens, data PIDs and timing of each interval")


@pytest.mark.parametrize("offset_ns", [0, 5.6, 11.1], ids=lambda offset_ns: f"clock+{offset_ns}ns")
def test_hs_iso_hbw(build_dir, capfd, offset_ns):
    """High-bandwidth ISO endpoints: two and three transactions in a microframe."""
    xe = build_dir / "bin/test_hs_iso_hbw.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = HighBandwidthDevice(clock, address=5, script=[])
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: ISO tokens, data PIDs and timing of each interval",
        "PASS: ISO intervals of one to three transactions",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd, verbosity=2,
                      simargs=["--max-cycles", "40000000"], timeout=1800)
