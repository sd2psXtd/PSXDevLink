"""Stream payloads between a Python console link and a compiled C responder."""

import subprocess
import sys

from devlink.frame import Kind, PAYLOAD_SIZE
from devlink.link import Link


def run(program):
    with subprocess.Popen([program], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as peer:
        console = Link(initiator=True)
        console.start(0x12345678)
        messages = [bytes([n]) * (1 + n * 7 % PAYLOAD_SIZE) for n in range(40)]
        queued = 0
        echoed = []
        corrupted = 0
        for poll in range(400):
            outgoing = console.prepare()
            peer.stdin.write(len(outgoing).to_bytes(2, "little") + outgoing)
            peer.stdin.flush()
            size = int.from_bytes(peer.stdout.read(2), "little")
            received = peer.stdout.read(size)
            if len(received) != size:
                raise RuntimeError("C responder stopped early")
            if received[4] == Kind.DATA and poll % 9 == 0:
                received = received[:17] + bytes((received[17] ^ 1,)) + received[18:]
                corrupted += 1
            exchanged = max(len(outgoing), len(received))
            console.complete(outgoing, received.ljust(exchanged, b"\0"))
            while True:
                payload = console.take()
                if not payload:
                    break
                echoed.append(payload)
            while queued < len(messages) and console.queue(messages[queued]):
                queued += 1
            if len(echoed) == len(messages):
                break
        peer.stdin.close()
        if peer.wait() or not corrupted or echoed != messages:
            raise RuntimeError("C/Python link exchange failed")


if __name__ == "__main__":
    run(sys.argv[1])
