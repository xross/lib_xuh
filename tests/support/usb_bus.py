"""Several devices on one high-speed bus, as below a hub, that answer control
transfers and simple bulk or interrupt transfers.

The bus is that of HighSpeedDevice (usb_hs_device.py). Each Device has an
address, or None while it is not on the bus. A token for an address that no
device has fails the test. The model also fails the test if a control transfer
starts, or a control endpoint gets a token, while another control transfer is
in progress: the devices share the host's control slots.

The bus runs until a device gets the vendor request REQUEST_DONE.
"""
from .usb_fs_device import DATA1, NAK, OUT, SETUP, STALL
from .usb_hs_device import HighSpeedDevice
from .usb_packets import ACK, DATA0, IN, SOF, crc5, data_packet, token

GET_STATUS, SET_ADDRESS, GET_DESCRIPTOR, SET_CONFIGURATION = 0, 5, 6, 9
CLEAR_FEATURE = 1
DESC_DEVICE, DESC_CONFIGURATION = 1, 2
VENDOR_IN, VENDOR_OUT = 0xc0, 0x40
REQUEST_PATTERN = 1     # Vendor IN: wLength bytes that count up from the low byte of wValue
REQUEST_STORE = 2       # Vendor OUT: the data stage is kept in Device.stored
REQUEST_DONE = 0xff     # Vendor OUT, no data: the bus model stops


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

    def __init__(self, name, descriptor, configuration, address=None):
        self.name = name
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
        self.no_halt = set()    # Endpoint addresses for which ClearFeature(ENDPOINT_HALT) gets STALL
        self.new_address = None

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
        if request_type == VENDOR_OUT and request == REQUEST_DONE:
            return b""
        return None


class Bus(HighSpeedDevice):
    idle_sofs = 400     # 50 ms with no transaction ends the test

    def __init__(self, clock, devices):
        super().__init__(clock, address=None, script=[])
        self.devices = devices
        self.transfer = None    # The control transfer in progress
        self.done = False

    def next_token(self):
        for _ in range(self.idle_sofs):
            packet = self.receive(timeout_us=1200)
            if packet[0] != SOF:
                return packet
            assert len(packet) == 3, f"Malformed SOF: {packet.hex()}"
            frame = packet[1] | ((packet[2] & 7) << 8)
            assert packet[2] >> 3 == crc5(frame), "Incorrect SOF CRC5"
        raise AssertionError(f"No transaction in {self.idle_sofs} microframes")

    def at(self, address):
        found = [device for device in self.devices if device.address == address]
        assert len(found) == 1, f"Token for address {address}, which {len(found)} devices have"
        return found[0]

    def control_complete(self, device, request):
        """For a subclass: `device` completed the control transfer `request`"""

    def handshake(self, pid):
        self.send(bytes((pid,)))

    def expect_ack(self, what):
        reply = self.receive(timeout_us=10)
        assert reply == bytes((ACK,)), f"{what}: no ACK: {reply.hex()}"

    def run_script(self):
        while not self.done:
            packet = self.next_token()
            pid = packet[0]
            value = packet[1] | (packet[2] << 8)
            address, endpoint = value & 0x7f, (value >> 7) & 0x0f
            assert pid in (SETUP, IN, OUT) and packet == token(pid, address, endpoint), \
                f"Malformed token {packet.hex()}"
            device = self.at(address)
            if endpoint == 0:
                self.control_token(device, pid)
            else:
                assert pid != SETUP, f"SETUP to endpoint {endpoint} of {device.name}"
                self.data_token(device, pid, endpoint)
        assert self.transfer is None, "The bus stopped in a control transfer"

    # Control transfers

    def control_token(self, device, pid):
        transfer = self.transfer
        if pid == SETUP:
            assert transfer is None, \
                f"SETUP to {device.name} in a control transfer to {transfer and transfer['device'].name}"
            packet = self.receive(timeout_us=10)
            assert packet[0] == DATA0 and len(packet) == 11 and packet == data_packet(DATA0, packet[1:9]), \
                f"SETUP data {packet.hex()}"
            self.handshake(ACK)
            setup = packet[1:9]
            request = (setup[0], setup[1], setup[2] | (setup[3] << 8), setup[4] | (setup[5] << 8),
                       setup[6] | (setup[7] << 8))
            device.requests.append(request)
            self.transfer = transfer = {"device": device, "request": request, "pid": DATA1,
                                        "data": b"", "reply": None}
            if request[0] & 0x80 or not request[4]:
                transfer["reply"] = device.control(*request, b"")
            transfer["stage"] = "status-in" if not request[4] else "in" if request[0] & 0x80 else "out"
            return
        assert transfer is not None and transfer["device"] is device, \
            f"Control token for {device.name} with no control transfer to it"
        request, stage = transfer["request"], transfer["stage"]
        if pid == IN:
            assert stage in ("in", "status-in"), f"{device.name}: IN token in the {stage} stage"
            if transfer["reply"] is None:
                self.handshake(STALL)
                self.transfer = None
                return
            if stage == "status-in":
                self.send(data_packet(DATA1, b""))
                self.expect_ack(f"{device.name} status")
                self.finish()
                return
            sent = len(transfer["data"])
            chunk = transfer["reply"][sent:sent + device.max_packet_0]
            self.send(data_packet(transfer["pid"], chunk))
            self.expect_ack(f"{device.name} control data")
            transfer["pid"] = DATA0 if transfer["pid"] == DATA1 else DATA1
            transfer["data"] += chunk
            if len(chunk) < device.max_packet_0 or len(transfer["data"]) == request[4]:
                transfer["stage"] = "status-out"
        else:
            assert stage in ("out", "status-out"), f"{device.name}: OUT token in the {stage} stage"
            packet = self.receive(timeout_us=10)
            if stage == "status-out":
                assert packet == data_packet(DATA1, b""), f"{device.name}: status {packet.hex()}"
                self.handshake(ACK)
                self.finish()
                return
            assert packet == data_packet(transfer["pid"], packet[1:-2]), f"{device.name}: data {packet.hex()}"
            # Whole packets of the device's control packet size, then the rest
            remaining = request[4] - len(transfer["data"])
            assert len(packet) - 3 == min(remaining, device.max_packet_0), \
                f"{device.name}: control OUT packet of {len(packet) - 3} bytes, {remaining} to come"
            self.handshake(ACK)
            transfer["pid"] = DATA0 if transfer["pid"] == DATA1 else DATA1
            transfer["data"] += packet[1:-2]
            if len(transfer["data"]) == request[4]:
                transfer["reply"] = device.control(*request, transfer["data"])
                transfer["stage"] = "status-in"

    def finish(self):
        device, request = self.transfer["device"], self.transfer["request"]
        self.transfer = None
        if device.new_address is not None:
            device.address, device.new_address = device.new_address, None
        if request[:2] == (VENDOR_OUT, REQUEST_DONE):
            self.done = True
        self.control_complete(device, request)

    # Bulk and interrupt transfers

    def data_token(self, device, pid, endpoint):
        key = endpoint | (0x80 if pid == IN else 0)
        toggle = device.toggles.get(key, DATA0)
        if pid == IN:
            queue = device.to_send.get(endpoint)
            if not queue:
                self.handshake(NAK)
                return
            self.send(data_packet(toggle, queue.pop(0)))
            self.expect_ack(f"{device.name} IN {endpoint}")
        else:
            packet = self.receive(timeout_us=10)
            assert packet == data_packet(toggle, packet[1:-2]), \
                f"{device.name} OUT {endpoint}: data {packet.hex()}"
            self.handshake(ACK)
            device.received.setdefault(endpoint, []).append(packet[1:-2])
        device.toggles[key] = DATA0 if toggle == DATA1 else DATA1
