# SPDX-License-Identifier: MIT
"""Loopback discovery, HTTPS recognition and MQTT over TLS. No real accounts."""
import http.server
import json
import os
from pathlib import Path
import socketserver
import ssl
import subprocess
import tempfile
import threading


def message(kind, data):
    size = len(data)
    prefix = bytearray([kind])
    while size > 127:
        prefix.append(128 | (size & 127))
        size >>= 7
    prefix.append(size)
    return bytes(prefix) + data


class Mqtt(socketserver.StreamRequestHandler):
    def packet(self):
        kind = self.rfile.read(1)
        if not kind:
            return 0, b""
        n = shift = 0
        while shift < 28:
            b = self.rfile.read(1)[0]
            n |= (b & 127) << shift
            if b < 128:
                return kind[0], self.rfile.read(n)
            shift += 7
        raise ValueError("invalid packet size")

    def handle(self):
        self.request.settimeout(60)
        kind, raw = self.packet()
        temp = b"tmp-id" in raw
        assert kind == 16
        if temp:
            assert b"test-temp" in raw
        else:
            assert b"sn_test-device" in raw and b"test-session" in raw
        self.wfile.write(message(32, bytes([0, 0])))
        kind, sub = self.packet()
        assert kind == 130
        topic = b"device/tmp-id/cmd" if temp else b"device/sn_test-device/cmd"
        assert topic in sub
        self.wfile.write(message(144, sub[:2] + bytes([1] if temp else [1, 1])))
        if temp:
            grant = json.dumps({"type": "auth_grant", "payload": {"device_id": "test-device",
                                "device_key": "fixture-key"}}).encode()
            self.wfile.write(message(48, len(topic).to_bytes(2, "big") + topic + grant))
        while True:
            kind, body = self.packet()
            if kind in (0, 224):
                return
            if kind == 192:
                self.wfile.write(message(208, b""))
            if kind == 50:
                length = int.from_bytes(body[:2], "big") + 2
                if temp:
                    assert body[2:length] == b"device/tmp-id/ack"
                    assert json.loads(body[length+2:]) == {"ack": True}
                    self.server.granted.set()
                self.wfile.write(message(64, body[length:length+2]))


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path.startswith("/v1/recognition/"):
            assert isinstance(self.connection, ssl.SSLSocket)
        if self.path == "/v1/recognition/requests/request-42/audio/i1":
            assert self.headers["Authorization"] == "Bearer test-session"
            self.send_response(200)
            self.send_header("Content-Type", "audio/wav")
            wav = (b"RIFF" + (38).to_bytes(4, "little") + b"WAVEfmt "
                   + bytes.fromhex("10000000 0100 0100 803e0000 007d0000 0200 1000")
                   + b"data" + bytes.fromhex("02000000 0500"))
            self.send_header("Content-Length", str(len(wav)))
            self.end_headers()
            self.wfile.write(wav)
            return
        if self.path == "/services":
            origin = self.server.base
            response = {k + "-srv": origin for k in ["device", "call", "ai", "voip", "tirtc"]}
            response["recognition-srv"] = self.server.recognition
            response["mqtt-srv"] = self.server.broker
        else:
            data = self.data()
            # The deployed VoIP service uses zero. Regular API envelopes use 200.
            voip = self.path == "/v1/voip/device/call"
            response = {"code": 0 if voip else 200, "data": data}
            if self.path == "/v1/call/room" and data is None:
                response = {"code": 200, "msg": "ok"}
        payload = json.dumps(response).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    do_POST = do_GET

    def data(self):
        path = self.path
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if path.startswith("/v1/recognition/"):
            assert self.headers["Authorization"] == "Bearer test-session"
            scheme = dict(scheme_id="s1", scheme_version=9)
            if path == "/v1/recognition/config":
                return dict(effective_enabled=True, usage=dict(used=3),
                            policy=dict(revision=3, enabled=True, allowed=True, monthly_limit=100, schemes=[scheme]),
                            schemes=[dict(**scheme, enabled=True, name="test", output_mode="text_audio")],
                            upload_limits=dict(max_audio_seconds=20, max_file_bytes=900000))
            task = dict(device_id="test-device", request_id="request-42")
            if path == "/v1/recognition/requests":
                assert self.command == "POST"
                from email.parser import BytesParser
                mime = BytesParser().parsebytes(b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n" + body)
                parts = {part.get_param("name", header="Content-Disposition"): part.get_payload(decode=True)
                         for part in mime.get_payload()}
                assert parts["request_id"] == b"request-42" and parts["config_revision"] == b"3"
                assert len(parts["files"]) == 64000 and parts["files"][246:248] == (4321).to_bytes(2, "little")
                assert parts["audio_format"] == b"pcm_s16le" and parts["sample_rate"] == b"16000"
                return dict(**task, status="queued", results=[], status_revision=1)
            assert path == "/v1/recognition/requests/request-42"
            item = dict(**scheme, item_id="i1", status="succeeded", order=1, output_mode="text_audio",
                        result=dict(alarm=False, summary="quiet", labels=[]), speech=dict(status="ready"))
            return dict(**task, status="succeeded", results=[item], status_revision=2)
        o = json.loads(body) if body else {}
        if path == "/v1/device/report":
            assert o["mac"] == "02:00:00:00:00:01"
            return dict(code="654321", temp_client_id="tmp-id", temp_token="test-temp")
        if path == "/v1/device/token":
            assert self.server.granted.is_set()
            assert self.headers["X-Device-Id"] == "test-device" and len(self.headers["X-Signature"]) == 44
            return dict(mqtt_token="test-session")
        assert self.headers["Authorization"] == "Bearer test-session"
        if path == "/v1/device/profile":
            assert o["firmware_version"] == "1.2.3"
            if o["hardware"]["chip_model"] == "fixture":
                assert o["build_number"] == 1000 and o["firmware_family"] == "xiaotai"
            else:
                assert o["hardware"] == dict(chip_model="测试", board_model='a"b', hw_rev="R1")
                assert o.get("build_number") == self.server.builds.pop(0) and "firmware_family" not in o
            assert o["profiles"]["stream"]["up_audio_streamid"] == 10
            assert o["profiles"]["voip"]["down_audio_mt"] == "alaw"
            return {}
        if path == "/v1/call/device/contacts":
            assert not body and "?" not in self.path
            people = [dict(type="device", device_id=f"d{i}", online=True) for i in range(16)]
            people[2].update(remark="Alias", device_name="Kitchen")
            people.append(dict(type="voip", device_id="wx-1", wx_app_id="a", wx_user_openid="o",
                               wx_model_id="m", name="WeChat"))
            return dict(contacts=people)
        if path == "/v1/voip/device/call":
            assert self.command == "POST" and self.headers["Content-Type"] == "application/json"
            assert o["wx_user_openid"] == "o" and o["wx_room_type"] in ("voice", "video")
            assert o["wx_app_id"] == "a" and o["wx_model_id"] == "m"
            assert o["wx_version_type"] == 0 and o["calling_timeout_sec"] == 30
            camera_status = 1 if o["wx_room_type"] == "voice" else 0
            assert o["wx_caller_camera_status"] == o["wx_listener_camera_status"] == camera_status
            return dict(call_id="pending-1" if camera_status else "pending-video")
        if path == "/v1/ai/token":
            return dict(token="t", peer_id="peer", role_id="r")
        if path == "/v1/call/group/device/assignment":
            return dict(room_id="r1", room_code="123456", assignment_version=3, desired_state="joined")
        if path == "/v1/call/group/device/connect-token":
            assert o["room_id"] == "r1" and o["assignment_version"] == 3 and set(o) == {"room_id", "assignment_version", "session_id"}
            assert len(o["session_id"]) == 32 and int(o["session_id"], 16)
            self.server.joining = o["session_id"]
            return dict(token="r", peer_id="room", heartbeat_seconds=1)
        if path == "/v1/call/group/device/presence":
            assert o["room_id"] == "r1" and o["assignment_version"] == 3
            assert o["state"] in ("joined", "left") and o["session_id"] == self.server.joining
            key = o["session_id"]
            if o["state"] == "joined":
                assert key not in self.server.finished
                self.server.reports[key] = self.server.reports.get(key, 0) + 1
            else:
                assert self.server.reports[key] >= 2
                self.server.finished.add(key)
            return {}
        if path in ("/v1/call/group/device/create", "/v1/call/group/device/join"):
            expected = self.server.room_passwords[path].pop(0)
            assert o["password"] == expected
            if path.endswith("/join"):
                assert o["room_code"] == ("123456" if expected else "000123")
            return dict(room_id="r1", room_code="123456", assignment_version=3, desired_state="joined")
        if path == "/v1/call/reject":
            assert o["reason"] == "decline"
            if o["room_id"] == "wake":
                self.server.wake.set()
            elif o["room_id"] == "slow":
                self.server.held_reject.touch()
                assert self.server.release.wait(5)
            else:
                assert o["room_id"] == "r2"
            return {}
        if path == "/v1/call/cancel":
            assert o["room_id"] == "r2"
            self.server.release.set()
            return {}
        if path == "/v1/call/group/device/leave":
            assert o["room_id"] == "r1" and o["assignment_version"] == 3
            return dict(desired_state="left", assignment_version=4)
        if path == "/v1/call/request":
            if o["targets"] == ["hold"]:
                self.server.held_dial.touch()
                assert self.server.wake.wait(3)
            else:
                assert o["targets"] == ["d2"] and o["call_type"] == "audio"
            return dict(room_id="r2")
        if path == "/v1/call/device/info":
            assert o["purpose"] == "call" and o["room_id"] == "r2" and o["device_id"] == "d2"
            return dict(token="device", device_id="d2")
        if path == "/v1/call/hangup":
            assert o["room_id"] == "r2" and o["reason"] == "hangup"
            return {}
        if path == "/v1/call/room":
            return None
        raise AssertionError(path)


def exercise(binary, runner=()):
    with tempfile.TemporaryDirectory() as t, \
            http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as recognition, \
            http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as web, \
            socketserver.ThreadingTCPServer(("127.0.0.1", 0), Mqtt) as broker:
        ca, key = str(Path(t)/"ca.pem"), str(Path(t)/"key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-keyout", key, "-out", ca, "-subj", "/CN=localhost", "-addext",
                        "subjectAltName=IP:127.0.0.1,DNS:localhost"], stderr=subprocess.DEVNULL, check=True)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(ca, key)
        # Discovery and ordinary endpoints use the shared 3.0 HTTP policy.
        web.base = "http://127.0.0.1:" + str(web.server_port)
        web.recognition = "https://127.0.0.1:" + str(recognition.server_port)
        web.broker = "mqtts://127.0.0.1:" + str(broker.server_address[1])
        web.granted = broker.granted = threading.Event()
        web.release, web.wake = threading.Event(), threading.Event()
        web.held_dial, web.held_reject = Path(t) / "held-call", Path(t) / "held-reject"
        web.reports, web.finished = {}, set()
        web.builds = [92, None]
        web.room_passwords = {"/v1/call/group/device/" + op: ["", "0042"]
                              for op in ("join", "create")}
        for server in (web, recognition, broker):
            if server is not web:
                server.socket = tls.wrap_socket(server.socket, server_side=True)
            threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            subprocess.run([*runner, str(binary), web.base + "/services", str(web.held_dial),
                            str(web.held_reject)], check=True, timeout=90,
                           env=dict(os.environ, XIAOTAI_CA_FILE=ca, XIAOTAI_STATE_DIR=t))
            assert not any(web.room_passwords.values()) and not web.builds
            assert web.finished == set(web.reports) and len(web.finished) == 1
            assert web.wake.is_set() and web.release.is_set()
        finally:
            web.shutdown()
            recognition.shutdown()
            broker.shutdown()
