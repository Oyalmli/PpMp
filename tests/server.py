"""examples/ping.ppmp on a free port, for the tests."""
import os
import socket
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def server():
    """Its source and the port."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    with open(os.path.join(ROOT, "examples", "ping.ppmp")) as f:
        source = f.read()
    swapped = "%02X%02X" % (port & 255, port >> 8)
    new = source.replace("7FA31F0210", "7F" + swapped + "0210").replace("8099", str(port))
    if sys.platform != "darwin":
        new = new.replace("0210 ", "0002 ").replace("0xFFFF 4 1 4", "1 2 1 4")
    assert swapped in new
    return new, port


def ask(port):
    with urllib.request.urlopen("http://127.0.0.1:%d/" % port, timeout=10) as r:
        return r.read()
