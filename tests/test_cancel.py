import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, FS_PER_NS, NAK, OUT, FullSpeedDevice
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

QUIET_NS = 300_000      # No token for a cancelled transfer for this time before a marker
BULK_IN, INTERRUPT, BULK_OUT = "bulk IN", "interrupt IN", "bulk OUT"
# What the marker packets of test_cancel/src/check.c mean to the peer: the
# endpoint whose transfer was cancelled before it, and what to accept next
MARKERS = {
    1: (None, None),            # The host is past the reset recovery
    2: (BULK_IN, BULK_IN),      # Cancelled while polled; then answer one IN
    3: (BULK_IN, BULK_IN),      # Cancelled while waited for; then answer one IN
    4: (INTERRUPT, None),       # Cancelled while it slept for its interval
    5: (BULK_OUT, BULK_OUT),    # Cancelled; then accept one OUT
    6: (None, BULK_IN),         # Answer one IN at once: cancelled too late
    7: (None, BULK_IN),         # Answer one IN: the next transfer on that slot
    8: (BULK_IN, None),         # A blocking call, cancelled from another task
    9: (None, None),            # The end
}


def pattern(length, seed):
    return bytes((seed + i) & 0xff for i in range(length))


def cancelling(device_type):
    """A device that refuses every packet until a marker tells it to accept one"""
    class CancelDevice(device_type):
        def run_script(self):
            marker = token(OUT, self.address, 2)
            names = {token(IN, self.address, 4): BULK_IN, token(IN, self.address, 1): INTERRUPT,
                     token(OUT, self.address, 3): BULK_OUT}
            last = dict.fromkeys(names.values(), 0)     # Time in ns of the last token of each
            refused = dict.fromkeys(names.values(), 0)  # Since the last marker
            accept = dict.fromkeys(names.values(), 0)
            in_payloads = [pattern(4, seed) for seed in (0x40, 0x50, 0x80, 0x90)]
            in_count = out_count = markers = 0
            while markers < len(MARKERS):
                packet = self.next_token()
                now = self.xsi.get_time() // FS_PER_NS
                if packet == marker:
                    expected = data_packet(DATA1 if markers & 1 else DATA0, bytes([markers + 1]))
                    assert self.receive(timeout_us=10) == expected, f"Marker {markers + 1}"
                    self.send(bytes((ACK,)))
                    markers += 1
                    cancelled, accepted = MARKERS[markers]
                    if cancelled:
                        assert refused[cancelled], f"Marker {markers}: no {cancelled} token was refused"
                        assert now - last[cancelled] >= QUIET_NS, \
                            f"Marker {markers}: {cancelled} token {now - last[cancelled]} ns before it"
                    if cancelled == INTERRUPT:
                        assert refused[INTERRUPT] <= 2, f"{refused[INTERRUPT]} tries of the sleeping slot"
                    assert sum(refused.values()) == refused[cancelled or BULK_IN], \
                        f"Marker {markers}: refused {refused}"
                    refused = dict.fromkeys(refused, 0)
                    if accepted:
                        accept[accepted] += 1
                    continue
                assert packet in names, f"Unexpected token {packet.hex()}"
                name = names[packet]
                last[name] = now
                if name == BULK_OUT:
                    data = self.receive(timeout_us=10)
                    # The cancelled packet and the next one both have DATA0
                    seed = 0x70 if accept[name] else 0x60
                    assert data == data_packet(DATA0, pattern(8, seed)), f"OUT data {data.hex()}"
                if not accept[name]:
                    self.send(bytes((NAK,)))
                    refused[name] += 1
                    continue
                accept[name] -= 1
                if name == BULK_OUT:
                    self.send(bytes((ACK,)))
                    out_count += 1
                else:
                    assert name == BULK_IN, "Interrupt IN is never answered"
                    self.send(data_packet(DATA1 if in_count & 1 else DATA0, in_payloads[in_count]))
                    assert self.receive(timeout_us=10) == bytes((ACK,)), "No ACK of the IN data"
                    in_count += 1
            assert in_count == len(in_payloads) and out_count == 1, f"{in_count} IN and {out_count} OUT accepted"
    return CancelDevice


@pytest.mark.parametrize("device_type", [HighSpeedDevice, FullSpeedDevice],
                         ids=lambda device_type: device_type.speed)
def test_cancel(build_dir, capfd, device_type):
    """Transfers that the device refuses are ended by XUH_CancelTransfer():
    the host stops its tries, and the slot works again afterwards."""
    xe = build_dir / "bin/test_cancel.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = cancelling(device_type)(clock, address=5, script=[])
    attached = {
        "high-speed": ["USB device: attach and host chirp complete"],
        "full-speed": ["USB device: full-speed attach and reset complete", "XUH full-speed device"],
    }[device.speed]
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        *attached,
        f"PASS: USB device completed 0 {device.speed} transactions",
        "PASS: transfers cancelled",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "60000000"], timeout=1800)
