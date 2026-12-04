"""TCP bench test. Default: no movement. --speed 150: short low-speed pulses.

Connect the computer to Wi-Fi chassis / 12345678 before running.
"""
import argparse
import socket
import time


class Chassis:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=3)
        self.file = self.sock.makefile('rb')

    def request(self, command, expected=None):
        self.sock.sendall(command.encode('ascii') + b'\n')
        response = self.file.readline(256).decode('ascii').strip()
        print(f'{command!r} -> {response}', flush=True)
        if not response or (expected is not None and response != expected):
            raise RuntimeError(f'Unexpected response: {response!r}')
        return response

    def status(self):
        tokens = self.request('?').split()
        if tokens[0] != 'P':
            raise RuntimeError('Missing telemetry')
        result = {'position': (int(tokens[1]), int(tokens[2])),
                  'speed': (int(tokens[4]), int(tokens[5])),
                  'fault': int(tokens[tokens.index('F')+1]),
                  'valid': int(tokens[tokens.index('OK')+1])}
        if result['fault'] or result['valid'] != 3:
            raise RuntimeError(f'Servo communication/startup fault: {result}')
        return result

    def close(self):
        self.file.close()
        self.sock.close()


def stopped(client):
    time.sleep(0.5)
    before = client.status()
    # This hardware reports occasional +/-50..100 speed samples at a fixed
    # position, with 3..4 counts of bidirectional position jitter. Check a
    # 500ms window with an 8-count (<1 degree) envelope, not one speed sample.
    for _ in range(5):
        time.sleep(0.1)
        after = client.status()
        deltas = tuple((b - a + 2048) % 4096 - 2048
                       for a, b in zip(before['position'], after['position']))
        if any(abs(x) > 8 for x in deltas):
            raise RuntimeError(f'Wheels still moving: encoder deltas={deltas}')
    print(f'stop check: stayed within 8 encoder counts for 500ms; final deltas={deltas}', flush=True)


def pulse(client, left, right):
    before = client.status()
    for _ in range(6):
        client.request(f'W {left} {right}', 'ok')
        time.sleep(0.1)
    after = client.status()
    # A stationary encoder must not be mistaken for a successful command.
    for i, requested in enumerate((left, right)):
        delta = (after['position'][i] - before['position'][i] + 2048) % 4096 - 2048
        print(f'wheel {i}: encoder delta={delta}, reported speed={after["speed"][i]}', flush=True)
        if requested and (abs(delta) < 15 or delta * requested <= 0):
            raise RuntimeError(f'Wheel {i} did not move in the commanded direction: delta={delta}')
        if not requested and abs(delta) > 15:
            raise RuntimeError(f'Uncommanded wheel {i} moved: delta={delta}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', default='192.168.4.1')
    parser.add_argument('--port', type=int, default=8888)
    parser.add_argument('--speed', type=int, default=0, help='0=no motion, otherwise 50..200 steps/s')
    args = parser.parse_args()
    if args.speed != 0 and not 50 <= args.speed <= 200:
        parser.error('--speed must be 0 or 50..200')
    client = Chassis(args.host, args.port)
    try:
        client.request('S', 'ok')
        client.request('T 600', 'ok')
        client.status()
        for invalid in ('J', 'W 1', 'W 1 2junk', 'T -1', 'W 99999999999999999999 0',
                        'J 100 0' + ' '*40 + 'junk', 'S\x00junk'):
            client.request(invalid, 'err command')
        client.request('W 0 0', 'ok')
        stopped(client)
        if args.speed:
            for label, wheels in [('left forward', (args.speed, 0)),
                                  ('left reverse', (-args.speed, 0)),
                                  ('right forward', (0, args.speed)),
                                  ('right reverse', (0, -args.speed))]:
                print(label, flush=True)
                pulse(client, *wheels)
                client.request('S', 'ok')
                stopped(client)
            print('Heartbeat timeout test', flush=True)
            pulse(client, args.speed, -args.speed)
            time.sleep(0.9)
            stopped(client)
            print('Disconnect test', flush=True)
            pulse(client, args.speed, -args.speed)
            client.close()
            time.sleep(1.2)  # Allow an independent 1Hz USB status log before reconnecting.
            client = Chassis(args.host, args.port)
            stopped(client)
        print('PASS: TCP bench checks' + (' including low-speed motion' if args.speed else ' (no motion)'), flush=True)
    finally:
        try:
            client.request('S', 'ok')
        finally:
            client.close()


if __name__ == '__main__':
    main()
