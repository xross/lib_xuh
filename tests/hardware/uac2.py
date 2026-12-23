"""Opt-in test. The caller reserves both adapters and supplies the two images."""
import os
from pathlib import Path

import Pyxrun


def test_uac2(tmp_path):
    host = os.environ["XUH_HOST_ADAPTER"]
    device = os.environ["XUH_DEVICE_ADAPTER"]
    mode = os.environ["XUH_AUDIO_MODE"]
    assert host and device and host != device
    assert mode in ("duplex", "loopback")
    host_xe = Path("examples/app_xuh_uac2/bin/app_xuh_uac2.xe")
    device_xe = Path(os.environ["XUH_DEVICE_XE"])
    assert host_xe.is_file() and device_xe.is_file()

    # Run the device from RAM. Keep both reservations until the host has
    # checked all three streams and disabled both alternate settings.
    with Pyxrun.Session(device_xe, device, timeout=15):
        assert Pyxrun.run(host_xe, adapter_id=host, timeout=15,
                          log_path=tmp_path / "host.log",
                          until=f"PASS: UAC2 {mode} 48000 Hz")
