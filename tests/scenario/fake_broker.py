"""A scripted MQTT 3.1.1 broker: records every packet, answers as told."""

import socket
import struct
import threading
import time
from collections import namedtuple

Packet = namedtuple("Packet", "kind topic payload qos retain time")

KINDS = {1: "CONNECT", 3: "PUBLISH", 8: "SUBSCRIBE", 10: "UNSUBSCRIBE", 12: "PINGREQ"}


def encode_length(n):
    out = bytearray()
    while True:
        byte, n = n % 128, n // 128
        out.append(byte | (0x80 if n else 0))
        if not n:
            return bytes(out)


def publish_packet(topic, payload, retain=False):
    body = struct.pack(">H", len(topic)) + topic.encode() + payload
    return bytes([0x30 | int(retain)]) + encode_length(len(body)) + body


class FakeBroker:
    def __init__(self, retained=None, connack_code=0, withhold_puback_for=None,
                 close_after_bytes_of=None, ack_delay=0.0, silent_subscribe=None):
        self.retained = dict(retained or {})
        self.connack_code = connack_code
        self.withhold = withhold_puback_for
        self.close_after = close_after_bytes_of          # (topic, bytes of the body)
        self.ack_delay = ack_delay
        self.silent_subscribe = silent_subscribe         # no SUBACK for this topic
        self.mute_ping = False                           # no PINGRESP: a dead path
        self.packets = []
        self.connect = {}
        self._conn = None
        self._lock = threading.Lock()
        self._listener = socket.socket()
        self._listener.bind(("127.0.0.1", 0))
        self._listener.listen()
        self.port = self._listener.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def close(self):
        self.drop()
        self._listener.close()

    def drop(self):
        conn, self._conn = self._conn, None
        if conn:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            conn.close()

    def publish(self, topic, payload, retain=False):
        self.send_raw(publish_packet(topic, payload.encode(), retain))

    def send_raw(self, data):
        with self._lock:
            self._conn.sendall(data)

    def publishes(self, topic=None):
        return [p for p in list(self.packets)
                if p.kind == "PUBLISH" and (topic is None or p.topic == topic)]

    def wait(self, predicate, timeout=3.0):
        """Poll until predicate(self) is truthy; returns it, or fails."""
        deadline = time.monotonic() + timeout
        while True:
            result = predicate(self)
            if result:
                return result
            if time.monotonic() > deadline:
                raise AssertionError("timed out; got %s" % [(p.kind, p.topic) for p in self.packets])
            time.sleep(0.005)

    def wait_publish(self, topic, count=1, timeout=3.0):
        return self.wait(lambda b: len(b.publishes(topic)) >= count and b.publishes(topic), timeout)

    def _accept(self):
        while True:
            try:
                conn, _ = self._listener.accept()
            except OSError:
                return
            self._conn = conn
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    @staticmethod
    def _exactly(conn, n):
        data = bytearray()
        while len(data) < n:
            chunk = conn.recv(n - len(data))
            if not chunk:
                raise ConnectionError
            data += chunk
        return bytes(data)

    def _serve(self, conn):
        try:
            while True:
                first = self._exactly(conn, 1)[0]
                length, shift = 0, 0
                while True:
                    byte = self._exactly(conn, 1)[0]
                    length |= (byte & 0x7F) << shift
                    shift += 7
                    if not byte & 0x80:
                        break
                if self.close_after and first >> 4 == 3:
                    head = self._exactly(conn, 2)
                    topic = self._exactly(conn, struct.unpack(">H", head)[0])
                    if topic.decode() == self.close_after[0]:
                        self._exactly(conn, self.close_after[1])
                        self.drop()
                        return
                    body = head + topic + self._exactly(conn, length - 2 - len(topic))
                else:
                    body = self._exactly(conn, length)
                self._handle(conn, first, body)
        except (ConnectionError, OSError):
            pass

    def _send(self, conn, data):
        with self._lock:
            conn.sendall(data)

    def _ack(self, conn, data):
        if self.ack_delay:
            time.sleep(self.ack_delay)
        self._send(conn, data)

    def _handle(self, conn, first, body):
        kind = KINDS.get(first >> 4, str(first >> 4))

        def string(at):
            n = struct.unpack_from(">H", body, at)[0]
            return body[at + 2:at + 2 + n].decode(), at + 2 + n

        topic, payload, qos, retain = None, None, 0, False
        if kind == "CONNECT":
            _, at = string(0)
            flags, keepalive = body[at + 1], struct.unpack_from(">H", body, at + 2)[0]
            client_id, at = string(at + 4)
            will_topic, at = string(at)
            will_payload, at = string(at)
            user, at = string(at)
            password, at = string(at)
            self.connect = dict(client_id=client_id, will_topic=will_topic, will_payload=will_payload,
                                will_qos=(flags >> 3) & 3, will_retain=bool(flags & 0x20),
                                keepalive=keepalive, user=user, password=password)
        elif kind == "PUBLISH":
            qos, retain = (first >> 1) & 3, bool(first & 1)
            topic, at = string(0)
            if qos:
                packet_id = body[at:at + 2]
                at += 2
            payload = body[at:].decode()
        elif kind in ("SUBSCRIBE", "UNSUBSCRIBE"):
            topic, _ = string(2)
        self.packets.append(Packet(kind, topic, payload, qos, retain, time.monotonic()))

        if kind == "CONNECT":
            self._ack(conn, bytes([0x20, 2, 0, self.connack_code]))
        elif kind == "PUBLISH" and qos and topic != self.withhold:
            self._ack(conn, b"\x40\x02" + packet_id)
        elif kind == "SUBSCRIBE" and topic != self.silent_subscribe:
            self._ack(conn, b"\x90\x03" + body[:2] + b"\x00")
            if topic in self.retained:
                self._send(conn, publish_packet(topic, self.retained[topic].encode(), True))
        elif kind == "UNSUBSCRIBE":
            self._ack(conn, b"\xb0\x02" + body[:2])
        elif kind == "PINGREQ" and not self.mute_ping:
            self._send(conn, b"\xd0\x00")
