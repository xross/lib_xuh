"""High-speed UTMI device peer that follows a script.

The script is that of FullSpeedDevice (usb_fs_device.py). The bus is that of
BulkInDevice (usb_device.py): the peer chirps during the reset, and a byte moves
on every 60 MHz UTMI clock, without gaps, in each direction.

The peer also times the host: see check_timing().
"""
import sys

from .usb_device import BulkInDevice
from .usb_fs_device import FS_PER_NS, OUT, FullSpeedDevice
from .usb_packets import ACK, IN, SOF


class HighSpeedDevice(FullSpeedDevice):
    speed = "high-speed"
    sof_period_ns = 125_000
    attach = BulkInDevice.attach
    chirp = BulkInDevice.chirp

    def __init__(self, clock, address, script):
        super().__init__(clock, address, script)
        self.ack_delays = []    # RxActive low to the host's ACK
        self.data_gaps = []     # End of a token to the host's data packet
        self.tokens = []        # (microframe index, offset from SOF in ns)
        self.packet_end = 0     # Of the last packet in either direction
        self.gap = 0            # From that end to the start of the last host packet

    def receive(self, timeout_us=250, max_bytes=1024):
        self.until(lambda: self.xsi.sample_port_pins(self.txv) == 1, timeout_us, "host packet")
        start = self.xsi.get_time()
        self.gap = start - self.packet_end
        packet = BulkInDevice.receive(self, timeout_us, max_bytes)
        if packet[0] == SOF:
            self.sof_starts.append(start)
        elif packet[0] in (IN, OUT):
            self.tokens.append((len(self.sof_starts) - 1, (start - self.sof_starts[-1]) / FS_PER_NS))
        elif packet[0] == ACK:
            self.ack_delays.append(start - self.packet_end)
        elif packet[0] & 3 == 3:
            self.data_gaps.append(start - self.packet_end)
        self.packet_end = self.xsi.get_time()
        return packet

    def send(self, packet):
        BulkInDevice.send(self, packet)
        self.packet_end = self.xsi.get_time()

    def check_timing(self):
        """Also check the host's packet spacing. USB 2.0 (7.1.18.2) allows a
        host 192 bit times, 400 ns, to answer a device's packet or to follow
        its own token."""
        super().check_timing()
        for what, delays in (("ACK", self.ack_delays), ("Data packet after a token", self.data_gaps)):
            delays = [t / FS_PER_NS for t in delays] or [0]
            print(f"{what}: {min(delays):.0f} to {max(delays):.0f} ns", file=sys.stderr)
            assert max(delays) <= 400, f"{what}: {max(delays):.0f} ns"
