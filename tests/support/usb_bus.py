"""Several devices on one high-speed bus, as below a hub, that answer control
transfers and simple bulk or interrupt transfers.

The bus is that of HighSpeedDevice (usb_hs_device.py). Each Device has an
address, or None while it is not on the bus. A token for an address that no
device has fails the test. The model also fails the test if a control transfer
starts, or a control endpoint gets a token, while another control transfer is
in progress: the devices share the host's control slots.

The bus runs until a device gets the vendor request REQUEST_DONE.

Hub is a device with downstream ports. A device on a port comes onto the bus,
at address 0, when the host has reset the port. A full-speed device is then
behind the transaction translator of the hub: the host reaches it only with
split transactions, which Bus.split() answers.
"""
import sys

from .usb_fs_device import DATA1, FS_PER_NS, NAK, OUT, SETUP, STALL
from .usb_hs_device import HighSpeedDevice
from .usb_packets import ACK, DATA0, IN, SOF, crc5, data_packet, token

GET_STATUS, SET_ADDRESS, GET_DESCRIPTOR, SET_CONFIGURATION = 0, 5, 6, 9
CLEAR_FEATURE = 1
DESC_DEVICE, DESC_CONFIGURATION = 1, 2
VENDOR_IN, VENDOR_OUT = 0xc0, 0x40
REQUEST_PATTERN = 1     # Vendor IN: wLength bytes that count up from the low byte of wValue
REQUEST_STORE = 2       # Vendor OUT: the data stage is kept in Device.stored
REQUEST_UNPLUG = 3      # Vendor OUT to a Hub, no data: take the device off port wValue
REQUEST_QUEUE = 4       # Vendor OUT: the data stage is a packet for IN endpoint wValue
REQUEST_PLUG = 5        # Vendor OUT to a Hub, no data: put the spare device on port wValue
REQUEST_MODEL = 6       # Vendor OUT, no data: for a subclass of Bus, in control_complete()
REQUEST_DONE = 0xff     # Vendor OUT, no data: the bus model stops

# Hub class
DESC_HUB = 0x29
HUB_IN, PORT_IN, PORT_OUT = 0xa0, 0xa3, 0x23
CLEAR_FEATURE, SET_FEATURE = 1, 3
PORT_ENABLE, PORT_RESET, PORT_POWER, C_PORT_CONNECTION = 1, 4, 8, 16
STATUS_CONNECTION, STATUS_ENABLE, STATUS_RESET = 0x0001, 0x0002, 0x0010
STATUS_POWER, STATUS_LOW_SPEED, STATUS_HIGH_SPEED = 0x0100, 0x0200, 0x0400
CHANGE_CONNECTION, CHANGE_RESET = 0x0001, 0x0010

SPLIT, NYET, MDATA, ERR = 0x78, 0x96, 0x0f, 0x3c


def device_descriptor(vendor, product, device_class=0, protocol=0, max_packet_0=64):
    return bytes((18, DESC_DEVICE, 0x00, 0x02, device_class, 0, protocol, max_packet_0,
                  vendor & 0xff, vendor >> 8, product & 0xff, product >> 8, 0x00, 0x01,
                  0, 0, 0, 1))


def configuration_descriptor(interfaces, extra=b""):
    """`interfaces`: (class, subclass, protocol, endpoints) of each, where
    `endpoints` are (bEndpointAddress, bmAttributes, wMaxPacketSize, bInterval).
    `extra` follows the configuration header, for a class descriptor."""
    body = bytes(extra)
    for number, (interface_class, subclass, protocol, endpoints) in enumerate(interfaces):
        body += bytes((9, 4, number, 0, len(endpoints), interface_class, subclass, protocol, 0))
        for address, attributes, max_packet, interval in endpoints:
            body += bytes((7, 5, address, attributes, max_packet & 0xff, max_packet >> 8, interval))
    total = 9 + len(body)
    return bytes((9, DESC_CONFIGURATION, total & 0xff, total >> 8, len(interfaces), 1, 0, 0x80, 50)) + body


class Device:
    """One device. `address` is None until the device is on the bus, then 0
    until the host gives it another."""

    def __init__(self, name, descriptor, configuration, address=None, speed="high"):
        self.name = name
        self.speed = speed      # "high", "full" or "low": for a Hub port
        self.descriptor = descriptor
        self.configuration_descriptor = configuration
        self.address = address
        self.max_packet_0 = descriptor[7]
        self.configuration = 0
        self.requests = []      # (bmRequestType, bRequest, wValue, wIndex, wLength) of each
        self.stored = []        # Data stages of REQUEST_STORE
        self.received = {}      # OUT endpoint number: payloads
        self.to_send = {}       # IN endpoint number: payloads not yet sent
        self.toggles = {}       # Endpoint address: next data PID
        self.refuse = {}        # Endpoint address: transactions to answer NAK first (-1: all)
        self.repeat = {}        # IN endpoint address: times to send the packet before again
        self.last_in = {}       # IN endpoint address: (data PID, payload) of the packet before
        self.interrupt = {}     # Interrupt IN endpoint number: its interval in frames
        self.stalled = set()    # Endpoint addresses that answer STALL
        self.tt = None          # The Hub whose transaction translator the device is behind
        self.no_halt = set()    # Endpoint addresses for which ClearFeature(ENDPOINT_HALT) gets STALL
        self.new_address = None
        self.deaf = False       # The device gives no answer

    def in_data(self, endpoint):
        """The next packet of an IN endpoint, or None for NAK"""
        queue = self.to_send.get(endpoint)
        return queue.pop(0) if queue else None

    def control(self, request_type, request, value, index, length, data):
        """The data for an IN request, b"" for a request with no data or OUT
        data that the device accepts, or None for STALL"""
        if request_type == 0x80 and request == GET_DESCRIPTOR:
            source = {DESC_DEVICE: self.descriptor,
                      DESC_CONFIGURATION: self.configuration_descriptor}.get(value >> 8)
            return None if source is None else source[:length]
        if request_type == 0x00 and request == SET_ADDRESS:
            self.new_address = value
            return b""
        if request_type == 0x00 and request == SET_CONFIGURATION:
            self.configuration = value
            return b""
        if request_type == 0x80 and request == GET_STATUS:
            return bytes(2)[:length]
        if request_type == 0x02 and request == CLEAR_FEATURE and value == 0:
            # ENDPOINT_HALT: the endpoint (wIndex) starts again with DATA0
            if index in self.no_halt:
                return None
            self.toggles[index] = DATA0
            return b""
        if request_type == VENDOR_IN and request == REQUEST_PATTERN:
            return bytes((value + i) & 0xff for i in range(length))
        if request_type == VENDOR_OUT and request == REQUEST_STORE:
            self.stored.append(data)
            return b""
        if request_type == VENDOR_OUT and request == REQUEST_QUEUE:
            self.to_send.setdefault(value, []).append(data)
            return b""
        if request_type == VENDOR_OUT and request in (REQUEST_DONE, REQUEST_MODEL):
            return b""
        return None


class Hub(Device):
    """A high-speed hub. `ports` has a Device or None for each downstream
    port, and `spares` a Device for a port number, which REQUEST_PLUG puts on
    that port. `bounces` has, for each port, the number of times that the
    connection of a new device changes again just after its report is
    cleared. `late` has the numbers of the ports whose device connects only
    a moment before the host first reads the status of its port: as a device
    that connects at the end of the time that the host gives the devices to
    connect. With `stable_ns`, the model fails the test for a port reset less
    than that time after the last change of the connection of the port.
    `short_reports` is the number of status change reports to send with no
    data first, and `short_reports_on_unplug` the number to send so after the
    next REQUEST_UNPLUG. `reconnect_on_clear` has, for a port number, a device that
    connects to the port, which has no device then, just before the host
    clears the connection report of the port: the clear removes the report
    of that connection too. `flaps` has the numbers of the ports whose
    connection changes one time after a port reset is complete: the model
    reports it at the next read of the port status. `deaf` has, for a port number, the number of port resets after
    which the device gives no answer (-1: all). Endpoint 1 is the status
    change endpoint. The first read of the
    port status after a port reset shows the reset in progress, and the
    second shows it complete. A full-speed device is then behind the
    transaction translator. A low-speed device gets no address.

    The translator keeps the result of each start-split until a
    complete-split collects it. It answers NYET to a complete-split that
    comes sooner than `transaction_ns` after the start-split: the time that
    the transaction takes on the full-speed side. A complete-split must come
    in a later microframe than the start-split, and than the complete-split
    before it for the same transaction.

    For an interrupt IN endpoint the translator gives no handshake to the
    start-split, which must come in the first microframe of a frame whose
    number is a multiple of the interval of the endpoint. It has the result
    for complete-splits two to four microframes later. `periodic` has what it
    does for the next start-splits, in order: "missed" (it does not see the
    start-split, and answers NYET to its three complete-splits) or, for a
    start-split that gets data from the device, "late" (NYET to the first
    complete-split), "last" (NYET to the first two), "corrupt" (the data has
    a bad CRC), a number of bytes (it gives those with the PID MDATA first,
    and the rest with the next complete-split; a negative number is the same
    with a bad CRC in the first part) or None (it gives the data with the first complete-split,
    as when the list is empty)."""

    def __init__(self, name, descriptor, configuration, ports, power_good=1, leaves_in_reset=(),
                 spares=None, deaf=None, late=()):
        super().__init__(name, descriptor, configuration, address=0)
        self.ports = list(ports)
        self.late = set(late)
        self.stable_ns = 0
        self.connected_at = [0] * len(ports)    # Time of the last change of the connection
        self.reset_after_ns = {}                # Port number: time from that to its first reset
        self.short_reports = 0
        self.short_reports_on_unplug = 0
        self.reconnect_on_clear = {}
        self.flaps = set()
        self.reset_done = [False] * len(ports)
        self.time = lambda: 0                   # The bus gives the simulated time, in fs
        self.deaf_resets = dict(deaf or {})     # Port number: resets after which its device is deaf
        self.spares = dict(spares or {})
        self.bounces = [0] * len(ports)
        self.leaves_in_reset = leaves_in_reset  # Port numbers whose device leaves during the reset
        self.status = [0] * len(ports)
        self.change = [0] * len(ports)
        self.reset_reads = [0] * len(ports)
        self.stall_reset_read = set()   # Port numbers: STALL to the first status read in a port reset
        self.features = []      # ("set" or "clear", feature, port) of each request
        # (port, token): [result, time of the start-split, microframe of the
        # last split, NYET to the next complete-split]
        self.results = {}
        self.transaction_ns = 60_000
        self.slow = 0           # Transactions whose first complete-split gets NYET
        self.periodic = []
        self.periodic_starts = 0
        self.busy = 0           # Start-splits to answer NAK first
        self.corrupt = 0        # Data packets of a complete-split to send with a bad CRC first
        self.silent_starts = 0      # Start-splits to give no answer first
        self.silent_completes = 0   # Complete-splits to give no answer first: the result is lost
        self.err_completes = 0      # Complete-splits of control or bulk to answer ERR first: the same
        self.starts = self.nyets = 0
        self.hub_descriptor = bytes((9, DESC_HUB, len(ports), 0x09, 0x00, power_good, 100, 0x00, 0xff))

    def in_data(self, endpoint):
        if endpoint != 1:
            return super().in_data(endpoint)
        bits = sum(2 << port for port, change in enumerate(self.change) if change)
        if bits and self.short_reports:
            self.short_reports -= 1
            return b""
        return bytes((bits,)) if bits else None

    def connect(self, port):
        """The connection of `port` (from 0) changes to connected now"""
        self.status[port] |= STATUS_CONNECTION
        self.change[port] |= CHANGE_CONNECTION
        self.connected_at[port] = self.time()

    def control(self, request_type, request, value, index, length, data):
        if request_type == HUB_IN and request == GET_DESCRIPTOR and value >> 8 == DESC_HUB:
            return self.hub_descriptor[:length]
        if request_type == VENDOR_OUT and request == REQUEST_PLUG:
            port = value - 1
            self.ports[port] = self.spares.pop(value)
            self.connect(port)
            return b""
        if request_type == VENDOR_OUT and request == REQUEST_UNPLUG:
            port = value - 1
            self.ports[port].address = None
            self.ports[port] = None
            self.short_reports, self.short_reports_on_unplug = self.short_reports_on_unplug, 0
            self.status[port] &= STATUS_POWER
            self.change[port] |= CHANGE_CONNECTION
            return b""
        if request_type not in (PORT_IN, PORT_OUT):
            return super().control(request_type, request, value, index, length, data)
        if not 1 <= index <= len(self.ports):
            return None
        port = index - 1
        device = self.ports[port]
        if request_type == PORT_IN and request == GET_STATUS:
            if index in self.late and self.status[port] & STATUS_POWER:
                self.late.remove(index)
                self.connect(port)
            if self.status[port] & STATUS_RESET and index in self.stall_reset_read:
                # The request fails. The reset goes on.
                self.stall_reset_read.remove(index)
                return None
            if self.status[port] & STATUS_RESET:
                self.reset_reads[port] += 1
                if self.reset_reads[port] == 2:
                    speed = {"high": STATUS_HIGH_SPEED, "full": 0, "low": STATUS_LOW_SPEED}[device.speed]
                    self.status[port] = STATUS_POWER | STATUS_CONNECTION | STATUS_ENABLE | speed
                    self.change[port] |= CHANGE_RESET
                    device.address = None if device.speed == "low" else 0
                    device.tt = self if device.speed == "full" else None
                    left = self.deaf_resets.get(index, 0)
                    device.deaf = left != 0
                    self.deaf_resets[index] = left - (left > 0)
                    self.reset_done[port] = True
            elif index in self.flaps and self.reset_done[port]:
                self.flaps.remove(index)
                self.connect(port)
            return bytes((self.status[port] & 0xff, self.status[port] >> 8, self.change[port], 0))[:length]
        if request == SET_FEATURE and value == PORT_POWER:
            self.status[port] |= STATUS_POWER
            if device and index not in self.late:
                self.connect(port)
        elif request == SET_FEATURE and value == PORT_RESET:
            assert self.status[port] & STATUS_CONNECTION, f"Reset of port {index} with no device"
            assert not self.bounces[port] and not self.change[port] & CHANGE_CONNECTION, \
                f"Reset of port {index} before its connection is stable"
            stable = (self.time() - self.connected_at[port]) / FS_PER_NS
            self.reset_after_ns.setdefault(index, stable)
            assert stable >= self.stable_ns, \
                f"Reset of port {index} {stable / 1000:.0f} us after its connection changed"
            # The hub enables a port at the end of its reset: two devices
            # could then answer at address 0
            in_reset = [number + 1 for number, status in enumerate(self.status) if status & STATUS_RESET]
            assert not in_reset, f"Reset of port {index} during the reset of port {in_reset[0]}"
            self.status[port] = (self.status[port] & ~STATUS_ENABLE) | STATUS_RESET
            self.reset_reads[port] = 0
            if index in self.leaves_in_reset:
                self.ports[port] = None
                self.status[port] = STATUS_POWER
                self.change[port] |= CHANGE_CONNECTION
        elif request == CLEAR_FEATURE and value == PORT_ENABLE:
            self.status[port] &= ~STATUS_ENABLE
            if device:
                device.address = None
        elif request == CLEAR_FEATURE and C_PORT_CONNECTION <= value < C_PORT_CONNECTION + 5:
            if value == C_PORT_CONNECTION and index in self.reconnect_on_clear and not device:
                self.ports[port] = self.reconnect_on_clear.pop(index)
                self.connect(port)
            self.change[port] &= ~(1 << (value - C_PORT_CONNECTION))
            if value == C_PORT_CONNECTION and self.bounces[port]:
                self.bounces[port] -= 1
                self.connect(port)
        else:
            return None
        self.features.append(("set" if request == SET_FEATURE else "clear", value, index))
        return b""


class Bus(HighSpeedDevice):
    idle_sofs = 400     # 50 ms with no transaction ends the test
    # A host follows its own packet after 88 to 192 bit times. The model
    # sees the packets at the edges of the 60 MHz clock.
    split_gap_ns = (150, 400)

    def __init__(self, clock, devices):
        super().__init__(clock, address=None, script=[])
        self.devices = devices
        for device in devices:
            device.time = lambda: self.xsi.get_time()
        self.transfer = None    # The control transfer in progress
        self.done = False
        self.split_gaps = []    # From each SPLIT token to the token after it, in ns
        self.frame = None       # Frame number of the last SOF
        self.frame_first = 0    # Number of SOFs up to the first of that frame

    def next_token(self):
        for _ in range(self.idle_sofs):
            packet = self.receive(timeout_us=1200)
            if packet[0] != SOF:
                return packet
            assert len(packet) == 3, f"Malformed SOF: {packet.hex()}"
            frame = packet[1] | ((packet[2] & 7) << 8)
            assert packet[2] >> 3 == crc5(frame), "Incorrect SOF CRC5"
            if frame != self.frame:
                self.frame, self.frame_first = frame, len(self.sof_starts)
        raise AssertionError(f"No transaction in {self.idle_sofs} microframes")

    def at(self, address):
        """The device that a token on the high-speed bus reaches"""
        found = [device for device in self.devices if device.address == address and device.tt is None]
        assert len(found) == 1, f"Token for address {address}, which {len(found)} devices have"
        return found[0]

    def control_complete(self, device, request):
        """For a subclass: `device` completed the control transfer `request`"""

    def handshake(self, pid):
        self.send(bytes((pid,)))

    def expect_ack(self, what):
        reply = self.receive(timeout_us=10)
        assert reply == bytes((ACK,)), f"{what}: no ACK: {reply.hex()}"

    @staticmethod
    def parse_token(packet):
        assert len(packet) == 3, f"Packet {packet.hex()} where a token must be"
        pid = packet[0]
        value = packet[1] | (packet[2] << 8)
        address, endpoint = value & 0x7f, (value >> 7) & 0x0f
        assert pid in (SETUP, IN, OUT) and packet == token(pid, address, endpoint), \
            f"Malformed token {packet.hex()}"
        return pid, address, endpoint

    def receive_data(self, what):
        """The (PID, payload) of the data packet of an OUT or SETUP"""
        packet = self.receive(timeout_us=10)
        assert packet[0] in (DATA0, DATA1) and packet == data_packet(packet[0], packet[1:-2]), \
            f"{what}: data {packet.hex()}"
        return packet[0], packet[1:-2]

    def run_script(self):
        # After the request that ends the test, the host can still have
        # results to collect from a hub
        while not self.done or any(device.results for device in self.devices if isinstance(device, Hub)):
            packet = self.next_token()
            if packet[0] == SPLIT:
                self.split(packet)
                continue
            pid, address, endpoint = self.parse_token(packet)
            device = self.at(address)
            if device.deaf:
                if pid != IN:
                    self.receive(timeout_us=10)     # Its data packet
                continue
            if pid == IN:
                result = self.transact(device, pid, endpoint, None)
                if isinstance(result, tuple):
                    self.send(data_packet(*result))
                    self.expect_ack(f"{device.name} IN {endpoint}")
                else:
                    self.handshake(result)
            else:
                data = self.receive_data(f"{device.name} endpoint {endpoint}")
                self.handshake(self.transact(device, pid, endpoint, data))
        assert self.transfer is None, "The bus stopped in a control transfer"

    def check_timing(self):
        super().check_timing()
        if self.split_gaps:
            low, high = min(self.split_gaps), max(self.split_gaps)
            print(f"Token after a SPLIT token: {low:.0f} to {high:.0f} ns", file=sys.stderr)
            assert self.split_gap_ns[0] <= low and high <= self.split_gap_ns[1], \
                f"Token {low:.0f} to {high:.0f} ns after a SPLIT token"

    # Split transactions

    def split(self, packet):
        assert len(packet) == 4, f"Malformed SPLIT token {packet.hex()}"
        fields = packet[1] | (packet[2] << 8) | (packet[3] << 16)
        value = fields & 0x7ffff
        assert fields >> 19 == crc5(value, 19), f"Incorrect CRC5 of the SPLIT token {packet.hex()}"
        hub = self.at(value & 0x7f)
        complete, port = (value >> 7) & 1, (value >> 8) & 0x7f
        assert isinstance(hub, Hub), f"SPLIT token for {hub.name}, which is not a hub"
        following = self.receive(timeout_us=2)
        self.split_gaps.append(self.gap / FS_PER_NS)
        pid, address, endpoint = self.parse_token(following)
        device = hub.ports[port - 1] if 1 <= port <= len(hub.ports) else None
        # The address is that of the start-split: the status stage of
        # SET_ADDRESS changes it before its complete-split
        assert device is not None and device.tt is hub and \
            (device.address == address or (complete and (port, following) in hub.results)), \
            f"Split transaction to port {port} of {hub.name} for address {address}"
        assert not (value >> 15) & 3, f"Speed and end bits of the SPLIT token {packet.hex()}"
        periodic = pid == IN and endpoint in device.interrupt
        assert value >> 17 == (3 if periodic else 2 if endpoint else 0), \
            f"Endpoint type {value >> 17} in the SPLIT token for endpoint {endpoint}"
        key = (port, following)
        microframe = len(self.sof_starts)
        if periodic:
            self.split_periodic(hub, device, complete, key, endpoint, microframe)
            return
        if not complete:
            data = None if pid == IN else self.receive_data(f"start-split to {device.name}")
            if hub.silent_starts:
                hub.silent_starts -= 1
                return
            if hub.busy:
                hub.busy -= 1
                self.handshake(NAK)
                return
            assert key not in hub.results, f"Start-split to {device.name} with a result not collected"
            # The hub tries a device that gives no answer three times, and
            # then has STALL as the result
            result = STALL if device.deaf else self.transact(device, pid, endpoint, data)
            hub.results[key] = [result, self.xsi.get_time(), microframe, hub.slow > 0]
            hub.slow -= hub.slow > 0
            hub.starts += 1
            self.handshake(ACK)
            return
        assert key in hub.results, f"Complete-split to {device.name} with no start-split"
        result, started, last, slow = hub.results[key]
        assert microframe > last, f"Complete-split to {device.name} in the microframe of the split before it"
        hub.results[key][2] = microframe
        if hub.silent_completes:
            # The host gets no answer and gives up. The hub drops the result.
            hub.silent_completes -= 1
            del hub.results[key]
            return
        if slow or (self.xsi.get_time() - started) / FS_PER_NS < hub.transaction_ns:
            hub.results[key][3] = False
            hub.nyets += 1
            self.handshake(NYET)
            return
        if hub.err_completes:
            # Not an answer that a hub gives for a control or bulk transaction
            hub.err_completes -= 1
            del hub.results[key]
            self.handshake(ERR)
            return
        if not isinstance(result, tuple):
            self.handshake(result)
        elif hub.corrupt:
            # The hub keeps the data: the host makes the complete-split again
            hub.corrupt -= 1
            packet = data_packet(*result)
            self.send(packet[:-1] + bytes((packet[-1] ^ 0xff,)))
            return
        else:
            self.send(data_packet(*result))     # The host sends no handshake
        del hub.results[key]

    def split_periodic(self, hub, device, complete, key, endpoint, microframe):
        """A split transaction of an interrupt IN endpoint"""
        if not complete:
            interval = device.interrupt[endpoint]
            assert microframe == self.frame_first and self.frame % interval == 0, \
                f"Start-split to {device.name} in microframe {microframe - self.frame_first} of frame " \
                f"{self.frame}, with an interval of {interval}"
            assert key not in hub.results, f"Start-split to {device.name} with a result not collected"
            hub.periodic_starts += 1
            if hub.periodic[:1] == ["missed"]:
                hub.periodic.pop(0)
                answers = [NYET] * 3
            else:
                result = self.transact(device, IN, endpoint, None)
                answers = [result]
                if isinstance(result, tuple) and hub.periodic:
                    what = hub.periodic.pop(0)
                    if what == "late":
                        answers = [NYET, result]
                    elif what == "last":
                        answers = [NYET, NYET, result]
                    elif what == "corrupt":
                        answers = [result + (True,)]
                    elif what:
                        first = abs(what)
                        answers = [(MDATA, result[1][:first]) + ((True,) if what < 0 else ()),
                                   (result[0], result[1][first:])]
            hub.results[key] = [answers, microframe, microframe]
            return                              # No handshake
        assert key in hub.results, f"Complete-split to {device.name} with no start-split"
        answers, started, last = hub.results[key]
        assert 2 <= microframe - started <= 4 and microframe > last, \
            f"Complete-split to {device.name} {microframe - started} microframes after the start-split"
        hub.results[key][2] = microframe
        answer = answers.pop(0)
        if isinstance(answer, tuple):
            packet = data_packet(*answer[:2])   # The host sends no handshake
            # The hub does not keep the data: there is no second try
            self.send(packet[:-1] + bytes((packet[-1] ^ 0xff,)) if len(answer) == 3 else packet)
        else:
            hub.nyets += answer == NYET
            self.handshake(answer)
        if not answers:
            del hub.results[key]

    # One transaction with a device, without the bus. `data` is the (PID,
    # payload) of an OUT or SETUP. The result is a handshake PID, or the
    # (PID, payload) of the data packet that answers an IN.

    def transact(self, device, pid, endpoint, data):
        if endpoint == 0:
            return self.control_transaction(device, pid, data)
        assert pid != SETUP, f"SETUP to endpoint {endpoint} of {device.name}"
        return self.data_transaction(device, pid, endpoint, data)

    def control_transaction(self, device, pid, data):
        transfer = self.transfer
        if pid == SETUP:
            assert transfer is None, \
                f"SETUP to {device.name} in a control transfer to {transfer and transfer['device'].name}"
            assert data[0] == DATA0 and len(data[1]) == 8, f"SETUP data {data[1].hex()}"
            setup = data[1]
            request = (setup[0], setup[1], setup[2] | (setup[3] << 8), setup[4] | (setup[5] << 8),
                       setup[6] | (setup[7] << 8))
            device.requests.append(request)
            self.transfer = transfer = {"device": device, "request": request, "pid": DATA1,
                                        "data": b"", "reply": None}
            if request[0] & 0x80 or not request[4]:
                transfer["reply"] = device.control(*request, b"")
            transfer["stage"] = "status-in" if not request[4] else "in" if request[0] & 0x80 else "out"
            return ACK
        assert transfer is not None and transfer["device"] is device, \
            f"Control token for {device.name} with no control transfer to it"
        request, stage = transfer["request"], transfer["stage"]
        if pid == IN:
            assert stage in ("in", "status-in"), f"{device.name}: IN token in the {stage} stage"
            if transfer["reply"] is None:
                self.transfer = None
                return STALL
            if stage == "status-in":
                self.finish()
                return DATA1, b""
            sent = len(transfer["data"])
            chunk = transfer["reply"][sent:sent + device.max_packet_0]
            result = transfer["pid"], chunk
            transfer["pid"] = DATA0 if transfer["pid"] == DATA1 else DATA1
            transfer["data"] += chunk
            if len(chunk) < device.max_packet_0 or len(transfer["data"]) == request[4]:
                transfer["stage"] = "status-out"
            return result
        assert stage in ("out", "status-out"), f"{device.name}: OUT token in the {stage} stage"
        if stage == "status-out":
            assert data == (DATA1, b""), f"{device.name}: status {data[1].hex()}"
            self.finish()
            return ACK
        assert data[0] == transfer["pid"], f"{device.name}: control data PID {data[0]:02x}"
        # Whole packets of the device's control packet size, then the rest
        remaining = request[4] - len(transfer["data"])
        assert len(data[1]) == min(remaining, device.max_packet_0), \
            f"{device.name}: control OUT packet of {len(data[1])} bytes, {remaining} to come"
        transfer["pid"] = DATA0 if transfer["pid"] == DATA1 else DATA1
        transfer["data"] += data[1]
        if len(transfer["data"]) == request[4]:
            transfer["reply"] = device.control(*request, transfer["data"])
            transfer["stage"] = "status-in"
        return ACK

    def finish(self):
        device, request = self.transfer["device"], self.transfer["request"]
        self.transfer = None
        if device.new_address is not None:
            device.address, device.new_address = device.new_address, None
        if request[:2] == (VENDOR_OUT, REQUEST_DONE):
            self.done = True
        self.control_complete(device, request)

    def data_transaction(self, device, pid, endpoint, data):
        key = endpoint | (0x80 if pid == IN else 0)
        if key in device.stalled:
            return STALL
        if device.refuse.get(key):
            device.refuse[key] -= device.refuse[key] > 0
            return NAK
        toggle = device.toggles.get(key, DATA0)
        if pid == IN:
            if device.repeat.get(key) and key in device.last_in:
                # As a device that did not get the handshake for its packet:
                # the same data, with the same data PID
                device.repeat[key] -= 1
                return device.last_in[key]
            payload = device.in_data(endpoint)
            if payload is None:
                return NAK
            device.toggles[key] = DATA0 if toggle == DATA1 else DATA1
            device.last_in[key] = (toggle, payload)
            return toggle, payload
        assert data[0] == toggle, f"{device.name} OUT {endpoint}: data PID {data[0]:02x}"
        device.received.setdefault(endpoint, []).append(data[1])
        device.toggles[key] = DATA0 if toggle == DATA1 else DATA1
        return ACK
