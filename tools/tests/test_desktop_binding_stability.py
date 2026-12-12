#!/usr/bin/env python3
"""Regression checks for desktop binding-to-online stability.

Covers:
1. POSIX SIGPIPE suppression in desktop entrypoints and network worker, plus
   SO_NOSIGPIPE on macOS MQTT sockets so peer-closed temporary binding sockets
   do not kill the process with signal 13 (-13) during desktop_thing_mqtt_close().
2. Non-blocking Keychain access across load/save/clear on macOS.
3. Heap allocation of desktop_thing_session_t in run_network() (avoiding ~80 KB
   stack frames on secondary pthreads).
4. TiRTC string option NUL-inclusive length and async WHIP peer/token retention.
5. Real TLS peer-closed MQTT disconnect behavioral check when libmosquitto +
   OpenSSL are available on the host.
"""

from pathlib import Path
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest

REPO = Path(__file__).resolve().parents[2]


class DesktopBindingStabilityTest(unittest.TestCase):
    def test_sigpipe_and_socket_hardening_guards(self):
        main_c = (REPO / "firmware/desktop/xiaotai-desktop/main.c").read_text(encoding="utf-8")
        net_c = (REPO / "platforms/desktop/src/desktop_network.c").read_text(encoding="utf-8")
        mqtt_c = (REPO / "platforms/desktop/src/desktop_thing_mqtt.c").read_text(encoding="utf-8")
        id_c = (REPO / "platforms/desktop/src/macos_thing_identity.c").read_text(encoding="utf-8")
        tirtc_c = (REPO / "platforms/desktop/src/desktop_tirtc.c").read_text(encoding="utf-8")
        sess_c = (REPO / "platforms/desktop/src/desktop_thing_session.c").read_text(encoding="utf-8")

        self.assertIn("signal(SIGPIPE, SIG_IGN)", main_c,
                      "main.c must ignore SIGPIPE on POSIX so peer-closed TLS MQTT sockets cannot kill the app")
        self.assertIn("signal(SIGPIPE, SIG_IGN)", net_c,
                      "desktop_network.c must ignore SIGPIPE on POSIX for all direct callers/tests")
        self.assertIn("SO_NOSIGPIPE", mqtt_c,
                      "desktop_thing_mqtt.c must enable SO_NOSIGPIPE on platforms that support it")
        self.assertIsNone(re.search(r"^\s*desktop_thing_session_t\s+session\s*;", net_c, re.M),
                          "run_network() must heap-allocate desktop_thing_session_t instead of putting ~80 KB on stack")
        self.assertNotIn("XIAOTAI_DESKTOP_TEST_PROFILE", id_c)
        self.assertNotIn("identity.bin", id_c)
        self.assertGreaterEqual(id_c.count("SecKeychainSetUserInteractionAllowed(false)"), 3,
                                "macos_thing_identity.c must guard load, save, and clear against modal Keychain deadlocks")
        self.assertIn("strlen(value) + 1U", tirtc_c,
                      "desktop_tirtc.c set_string must pass NUL-inclusive length matching starter_tirtc.c")
        self.assertIn("ai_audio_subscribed", tirtc_c,
                      "desktop_tirtc.c must avoid duplicate TiRtcSubscribeAudio calls in AI sessions")
        self.assertIn("session->mqtt.acknowledged", sess_c)

    def test_real_tls_peer_closed_mqtt_close_does_not_sigpipe(self):
        if sys.platform != "darwin":
            self.skipTest("requires macOS SO_NOSIGPIPE")
        cc = shutil.which("clang")
        openssl_bin = shutil.which("openssl")
        if not cc or not openssl_bin:
            self.skipTest("requires clang and openssl")
        # Only run when Homebrew mosquitto headers & libs are present on macOS host.
        inc_candidates = [Path("/opt/homebrew/include"), Path("/usr/local/include")]
        lib_candidates = [Path("/opt/homebrew/lib"), Path("/usr/local/lib")]
        inc = next((p for p in inc_candidates if (p / "mosquitto.h").exists()), None)
        lib = next((p for p in lib_candidates if (p / "libmosquitto.dylib").exists()), None)
        if not inc or not lib:
            self.skipTest("requires Homebrew libmosquitto")

        with tempfile.TemporaryDirectory(prefix="xt-mqtt-sigpipe-") as tmp:
            td = Path(tmp)
            ca_key, ca_crt = td / "ca.key", td / "ca.crt"
            srv_key, srv_csr, srv_crt = td / "srv.key", td / "srv.csr", td / "srv.crt"
            ext = td / "ext.cnf"
            ext.write_text(
                "subjectAltName=IP:127.0.0.1,DNS:localhost\n"
                "basicConstraints=CA:FALSE\n"
                "keyUsage=digitalSignature,keyEncipherment\n"
                "extendedKeyUsage=serverAuth\n",
                encoding="utf-8",
            )
            subprocess.check_call([openssl_bin, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                                   "-keyout", str(ca_key), "-out", str(ca_crt), "-days", "1",
                                   "-subj", "/CN=XiaoTaiTestCA"], stderr=subprocess.DEVNULL)
            subprocess.check_call([openssl_bin, "req", "-newkey", "rsa:2048", "-nodes",
                                   "-keyout", str(srv_key), "-out", str(srv_csr),
                                   "-subj", "/CN=127.0.0.1"], stderr=subprocess.DEVNULL)
            subprocess.check_call([openssl_bin, "x509", "-req", "-in", str(srv_csr),
                                   "-CA", str(ca_crt), "-CAkey", str(ca_key), "-CAcreateserial",
                                   "-out", str(srv_crt), "-days", "1", "-extfile", str(ext)],
                                  stderr=subprocess.DEVNULL)

            # Minimal TLS server that completes handshake, reads CONNECT, replies CONNACK,
            # then abruptly closes the TCP socket (simulating broker tearing down temp MQTT).
            srv_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            srv_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            srv_sock.bind(("127.0.0.1", 0))
            port = srv_sock.getsockname()[1]
            srv_sock.listen(1)
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(str(srv_crt), str(srv_key))

            errors = []
            srv_sock.settimeout(5)

            def serve_once():
                conn = None
                try:
                    raw, _ = srv_sock.accept()
                    conn = ctx.wrap_socket(raw, server_side=True)
                    conn.settimeout(2.0)
                    if conn.recv(512)[:1] != b"\x10":
                        raise ValueError("expected MQTT CONNECT")
                    # MQTT CONNACK (session present=0, rc=0)
                    conn.sendall(b"\x20\x02\x00\x00")
                    # Abruptly drop TCP socket to trigger SIGPIPE on client disconnect write.
                    sub = conn.recv(512)
                    if sub[:1] != b"\x82" or len(sub) < 5 or sub[1] >= 128:
                        raise ValueError("expected short MQTT SUBSCRIBE")
                    conn.sendall(b"\x90\x03" + sub[2:4] + b"\x01")
                except Exception as exc:
                    errors.append(exc)
                finally:
                    if conn:
                        try:
                            conn.close()
                        except Exception:
                            pass
                    srv_sock.close()

            th = threading.Thread(target=serve_once, daemon=True)
            th.start()

            probe_c = td / "probe.c"
            probe_bin = td / "probe"
            probe_c.write_text(
                """
#include <mosquitto.h>
#include <signal.h>
#include <poll.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "desktop_thing_mqtt.h"

static void dummy_rx(void *ctx, uint32_t gen, const char *p, size_t n) {
    (void)ctx; (void)gen; (void)p; (void)n;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    signal(SIGPIPE, SIG_DFL);
    mosquitto_lib_init();
    desktop_thing_services_t svc;
    memset(&svc, 0, sizeof(svc));
    snprintf(svc.mqtt_host, sizeof(svc.mqtt_host), "127.0.0.1");
    svc.mqtt_port = (unsigned)atoi(argv[1]);
    desktop_thing_mqtt_t mqtt;
    memset(&mqtt, 0, sizeof(mqtt));
    /* Do NOT call signal(SIGPIPE, SIG_IGN) here: verify SO_NOSIGPIPE inside
     * desktop_thing_mqtt.c alone prevents SIGPIPE on peer-closed disconnect! */
    if (!desktop_thing_mqtt_open(&mqtt, &svc, 1, true, "tmp-client", "tmp-tok", dummy_rx, NULL)) {
        mosquitto_lib_cleanup();
        return 3;
    }
    for (int i = 0; i < 75 && !mqtt.ready; ++i) {
        if (!desktop_thing_mqtt_poll(&mqtt, 40)) break;
    }
    if (!mqtt.ready) return 4;
    struct pollfd pfd = { .fd = mosquitto_socket(mqtt.client), .events = POLLIN };
    char ch;
    if (poll(&pfd, 1, 2000) <= 0 || recv(pfd.fd, &ch, 1, MSG_PEEK) != 0) return 5;
    desktop_thing_mqtt_close(&mqtt);
    mosquitto_lib_cleanup();
    return 0;
}
""",
                encoding="utf-8",
            )
            subprocess.check_call([
                cc, "-std=c11", "-DXIAOTAI_TEST_CA=1",
                f"-I{REPO / 'platforms/desktop/include'}",
                f"-I{inc}",
                str(probe_c),
                str(REPO / "platforms/desktop/src/desktop_thing_mqtt.c"),
                f"-L{lib}", "-lmosquitto",
                f"-Wl,-rpath,{lib}",
                "-o", str(probe_bin),
            ])
            env = {
                "PATH": "/usr/bin:/bin",
                "XIAOTAI_DESKTOP_TEST_PROFILE": str(td),
                "XIAOTAI_DESKTOP_TEST_CA_FILE": str(ca_crt),
            }
            res = subprocess.run([str(probe_bin), str(port)], env=env, timeout=10)
            th.join(timeout=2.0)
            self.assertFalse(th.is_alive())
            self.assertEqual(errors, [])
            self.assertEqual(res.returncode, 0,
                             f"desktop_thing_mqtt_close exited with {res.returncode} (SIGPIPE is -13)")


if __name__ == "__main__":
    unittest.main()
