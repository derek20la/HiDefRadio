#!/usr/bin/env python3
"""rtltcp_stall.py - a stand-in rtl_tcp server that goes silent (1.5.2, harness only).

    python3 rtltcp_stall.py PORT STEP [STEP ...]

One STEP per connection, in order; the last one repeats. Like the real server it serves one client
at a time. A STEP is a list of parts joined by "+":
    play:S    samples in real time for S seconds (play = for ever); a connection's first
              play:S counts from the client's first frequency command
    quiet:S   nothing for S seconds, the connection stays open (quiet = until the client goes)
    drip:S    one byte a second for S seconds (a network that hardly moves)
    close     the server closes the connection
    refuse    (alone, last) no more connections: they are refused
    nohello   (alone) the connection is accepted, but not even the greeting comes
The samples are a bare carrier (silence on FM), so no recording is needed. Every connection, command
and part is printed with the seconds since the start.
"""
import select, socket, struct, sys, time

port, steps = int(sys.argv[1]), sys.argv[2:]
RATE = 1488375
BLOCK = bytes([200, 128]) * 32768
t0 = time.monotonic()
def say(text): print(f"{time.monotonic() - t0:7.2f}  {text}", flush=True)

def listen():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', port)); s.listen(1)
    return s

tuned = False
class Gone(Exception): pass
def commands(conn, wait):
    """The client's commands for `wait` seconds; Gone when it has closed the connection."""
    global tuned
    end = time.monotonic() + wait
    while True:
        left = end - time.monotonic()
        if not select.select([conn], [], [], max(0, left))[0]: return
        try: d = conn.recv(4096)
        except OSError: raise Gone
        if not d: raise Gone
        for i in range(0, len(d) - 4, 5):
            if d[i] == 1: tuned = True
            if d[i] in (1, 3, 4): say(f"   {({1: 'freq', 3: 'gain mode', 4: 'gain'})[d[i]]} {struct.unpack('>I', d[i+1:i+5])[0]}")

def serve(conn, step):
    global tuned
    tuned = False
    if step != 'nohello': conn.sendall(b'RTL0' + struct.pack('>II', 5, 29))
    for part in step.split('+'):
        name, _, secs = part.partition(':')
        secs = float(secs) if secs else 1e9
        say(f"   {part}")
        start = first = time.monotonic(); sent = 0
        if name == 'close': return
        while time.monotonic() - first < secs:
            if name == 'play' and not tuned: first = time.monotonic()
            if name == 'play':
                conn.sendall(BLOCK); sent += len(BLOCK)
                commands(conn, max(0, sent / 2 / RATE - (time.monotonic() - start)))
            elif name == 'drip':
                conn.sendall(b'\x80'); commands(conn, 1.0)
            else:                       # quiet, nohello
                commands(conn, min(0.2, max(0, secs - (time.monotonic() - first))))

srv = listen(); say(f"listening on {port}")
n = 0
while True:
    step = steps[min(n, len(steps) - 1)]; n += 1
    if step == 'refuse': time.sleep(1); continue
    conn, _ = srv.accept()
    say(f"connection {n}: {step}")
    if steps[min(n, len(steps) - 1)] == 'refuse': srv.close()
    try: serve(conn, step)
    except (Gone, OSError): say("   the client has gone")
    conn.close()
