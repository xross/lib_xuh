lib_xuh simulator tests
=======================

The simulator tests run the real XUH manager and transfer code against small
Python device peers at the digital UTMI boundary. They do not model a physical
cable, enumerate a complete device, or require attached hardware.

Activate XTC Tools 15.3.1 and a Python virtual environment, then run from the
repository root::

    python -m pip install -r tests/requirements.txt
    cmake -G "Unix Makefiles" -S tests -B build-tests
    python -m pytest tests --build-dir build-tests -v

The XS3 fixture uses a 600 MHz system clock, a 100 MHz reference clock and a
60 MHz Python-driven USB clock. Its FB265 simulator package exposes the pins
used to observe UTMI traffic. It is compiled in single-issue mode to match the
host assembly entry points. A simulator-only define reduces connection debounce
to 100 microseconds; normal builds keep the existing 100 millisecond debounce.

``test_short_bulk_in`` binds endpoint slot 1 to endpoint 4 at address 5. The peer
checks the host's IN token and CRC5, returns a seven-byte DATA0 packet with CRC16,
and checks the host ACK. The application checks the byte count, payload and guard
bytes around receive storage, and the peer checks that only start-of-frame
packets follow the transfer. Both peer waits and the simulator run are bounded;
success requires the packet checks and application completion messages, not just
reaching the cycle limit.

``test_hs_bulk_out`` sends high-speed OUT packets of 0 to 10, 13 and 18 bytes
to a peer that checks each token, data PID, payload and CRC16, and ACKs it.

``test_fs_transfers`` runs the transport against a full-speed peer
(``support/usb_fs_device.py``), which does not chirp during the reset and moves
one byte every 40 UTMI clocks in each direction, as a full-speed PHY does, and
drops RxActive one clock after the last byte, as the high-speed peer does. One
run makes a scripted sequence of transfers: IN packets that end at each
position in a word, a NAK, a repeated data toggle, a corrupted CRC, a 64-byte
packet, OUT packets of 13, 0 and 6 bytes, a STALL and a device that does not
answer. Its build shortens the reset and the period after it. It takes about
a minute.

``test_answers`` runs at both speeds, with one application and script. The peer
gives each answer that a device can: data packets of several lengths, NAK, NYET,
STALL, silence, a repeated toggle, a bad CRC and an unexpected packet. A good
transfer after each error checks that the transport recovers.

``test_async`` uses one polling client and five busy threads. With the
manager, this gives seven active threads (85.7 MIPS each). The test runs at
USB clock offsets of 0, 5.6 and 11.1 ns. The peer checks the ACK time for a
zero-length DATA1 status packet after SETUP. It then checks 48-byte ISO IN
and OUT packets in each of ten consecutive microframes. It injects a CRC
error, checks feedback in microframe eight, and NAKs a bulk OUT once. The
client leaves the bulk result unread until the end, checks the original
service tick, and switches back to blocking OUT with the next data PID.

``test_hs_load`` sends and receives high-speed packets of 512 bytes and of every
tail length while six other threads run without waiting. That leaves the host
600 / 7 = 85.7 MIPS during a transfer, close to the least it supports. A burst
of 16 full OUT packets crosses a microframe boundary. The peer checks that
multiple packets fit in one microframe, that some start at least 75 µs after
SOF and that no token starts in the last 30 µs. The test runs at three USB
clock offsets. The UTMI peer models byte transfers, not physical bit stuffing.

``test_hs_iso`` alternates ISO OUT and IN in the same high-speed microframe
with six busy threads at the same three clock offsets as ``test_hs_load``.
It checks DATA0, no handshakes or retries, packet
lengths from zero to 1024 bytes, feedback every eight microframes, and
recovery after size, CRC, PID, handshake and timeout errors. The peer also
sends a malformed 1056-byte payload. The client checks the buffer guard,
then rebinds both slots for bulk transfers and checks ACKs and toggles.

``test_slots`` runs at both speeds. The peer refuses every packet of a transfer
on one slot, and checks that transfers on the last OUT and IN slots still get
their turn. It checks the reset recovery period (shortened to 1 ms in this
build). At high speed, the peer also refuses the first packet on the last OUT
slot. It checks that both slots wait until the next microframe to retry and
that other transfers can complete in a microframe with a NAK. At full speed
it checks at most one transaction per tick and none in the last tick of a frame.

During the second bus reset the high-speed peers give a K of 1 us before their
chirp, which the host must ignore.

The peers for these tests and ``test_fs_transfers`` also check that
start-of-frame packets do not drift, and the high-speed one
(``support/usb_hs_device.py``) that the host's ACK and data packets come within
400 ns.

``pytest.ini`` selects this library suite by default. The player's native and
pipeline fixtures live in the separate ``sw_usb_media_player`` repository.

UAC2 hardware test
------------------

Run ``tests/hardware/uac2.py`` explicitly. It is outside default test
discovery. Connect the XK-EVK-XU316 host directly to the XK-AUDIO-316-MC
device by USB. Connect an XTAG to each board. Reserve both boards before
running the test. The test loads the device into RAM, starts the host with
xSCOPE and requires the selected mode's pass message within 15 seconds
of starting the host.

Use XTC Tools 15.3.1 and the Python environment and requirements above.
Build the device in a separate sandbox: the host and device use different
``lib_xud`` revisions. The following commands start in the ``lib_xuh``
repository root. Set ``SW_USB_AUDIO`` to the absolute path of the reference
design checkout. Set ``XUH_HOST_ADAPTER`` and ``XUH_DEVICE_ADAPTER`` to
the respective XTAG serial numbers in the test environment.

For a duplex test with the normal device firmware::

    app="$SW_USB_AUDIO/app_usb_aud_xk_316_mc"
    cmake -G "Unix Makefiles" -S "$app" -B "$app/build" -DEXTRA_BUILD_FLAGS=
    xmake -C "$app/build" -j3 2AMi8o8xxxxxx
    cmake -G "Unix Makefiles" -S examples/app_xuh_uac2 -B build-uac2 -DUAC2_LOOPBACK=OFF
    xmake -C build-uac2 -j3
    export XUH_DEVICE_XE="$app/bin/2AMi8o8xxxxxx/app_usb_aud_xk_316_mc_2AMi8o8xxxxxx.xe"
    XUH_AUDIO_MODE=duplex python -m pytest -vs tests/hardware/uac2.py

For digital I2S loopback through the four PCM5122 DACs, use the board's
I2S jumper settings and rebuild both images in the same build directories.
Keep the device's software loopback disabled. The host checks the returned
data but cannot identify which path returned it. Use the duplex commands
to switch back::

    cmake -S "$app" -B "$app/build" "-DEXTRA_BUILD_FLAGS=-DI2S_LOOPBACK=1;-DUSB_LOOPBACK=0"
    xmake -C "$app/build" -j3 2AMi8o8xxxxxx
    cmake -S examples/app_xuh_uac2 -B build-uac2 -DUAC2_LOOPBACK=ON
    xmake -C build-uac2 -j3
    XUH_AUDIO_MODE=loopback python -m pytest -vs tests/hardware/uac2.py

Both modes require 16000 packets per data endpoint and 2000 feedback
packets with no transfer errors or service gaps. Each IN packet must contain
five to seven complete sample frames. The total must be within 160 frames
of 96000. Feedback must be within 0.01 of six frames per microframe.
Loopback also requires at most 480 frames of initial silence, followed
by an uninterrupted sequence from frame zero on all eight channels.
Playback ends with some frames still in the device FIFO. Only frames
returned before capture stops are compared.

Verified with ``sw_usb_audio`` at ``f5bd9db``, ``lib_xua`` at ``12b412c3``,
``lib_board_support`` v1.5.0 and device ``lib_xud`` v4.0.1. The board
configures the digital return in ``xk_audio_316_mc_ab_AudioHwInit()``.
The host uses the revision in
``lib_xuh/lib_build_info.cmake``.
