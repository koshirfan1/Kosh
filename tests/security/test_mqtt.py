#!/usr/bin/env python3
"""Integration tests for the mqtt package (src/mqtt_lib.c + src/net_lib.c) against a REAL mosquitto broker and
against hostile fake brokers.

    apt install mosquitto openssl ; pip install cryptography
    python3 tests/security/test_mqtt.py        (Linux/macOS; skips if mosquitto / openssl are missing)

Covers: plain text refused unless explicitly allowed (and no connection is even attempted), TLS defaults
(self-signed refused, host name mismatch refused, expired certificate refused, trusted private CA works), auth,
QoS 0/1 round trips, retained messages, wildcards, binary payloads (NUL bytes), big payloads, topic / filter
validation, unique client ids, connection limit, keep-alive, timeouts (silent broker, slow-drip broker),
and ~20 kinds of malformed or hostile packets (none may crash or hang the client).
"""
import os, random, shutil, socket, struct, subprocess, sys, tempfile, threading, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KOSH = os.environ.get("KOSH", os.path.join(ROOT, "kosh"))
passed = failed = 0
def check(name, cond, detail=""):
    global passed, failed
    if cond: passed += 1
    else:
        failed += 1
        print("  \u2717  FAIL  " + name + ("\n       " + str(detail)[:700] if detail != "" else ""))

MOSQ = shutil.which("mosquitto")
if not MOSQ or not shutil.which("openssl") or os.name == "nt":
    print("SKIP: mosquitto / openssl not available (or Windows)"); sys.exit(0)
try:
    from cryptography import x509
    from cryptography.x509.oid import NameOID
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    import datetime, ipaddress
except Exception as e:
    print("SKIP: python 'cryptography' missing (%s)" % e); sys.exit(0)

tmp = tempfile.mkdtemp(prefix="kosh_mqtt_")
L = lambda p: p.replace("\\", "/")

def make_cert(name, ip="127.0.0.1", days_from=-1, days_to=2):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    subj = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, ip)])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(subj).issuer_name(subj).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now + datetime.timedelta(days=days_from))
            .not_valid_after(now + datetime.timedelta(days=days_to))
            .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address(ip))]), critical=False)
            .sign(key, hashes.SHA256()))
    c, k = os.path.join(tmp, name + ".crt"), os.path.join(tmp, name + ".key")
    open(c, "wb").write(cert.public_bytes(serialization.Encoding.PEM))
    open(k, "wb").write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
    return c, k
good_c, good_k = make_cert("good")
exp_c, exp_k = make_cert("expired", days_from=-10, days_to=-5)
wrong_c, wrong_k = make_cert("wrongip", ip="10.9.8.7")

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p
P_PLAIN, P_TLS, P_EXP, P_WRONG = (free_port() for _ in range(4))
pw = os.path.join(tmp, "pw.txt")
subprocess.run(["mosquitto_passwd", "-b", "-c", pw, "ann", "s3cret"], capture_output=True, check=True)
conf = os.path.join(tmp, "m.conf")
open(conf, "w").write("""user root
per_listener_settings true
listener %d 127.0.0.1
allow_anonymous true
listener %d 127.0.0.1
allow_anonymous false
password_file %s
certfile %s
keyfile %s
listener %d 127.0.0.1
allow_anonymous true
certfile %s
keyfile %s
listener %d 127.0.0.1
allow_anonymous true
certfile %s
keyfile %s
""" % (P_PLAIN, P_TLS, pw, L(good_c), L(good_k), P_EXP, L(exp_c), L(exp_k), P_WRONG, L(wrong_c), L(wrong_k)))
broker = subprocess.Popen([MOSQ, "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t0 = time.time()
while time.time() - t0 < 8:
    try: socket.create_connection(("127.0.0.1", P_PLAIN), 0.3).close(); break
    except OSError: time.sleep(0.1)
else:
    print("SKIP: mosquitto did not start"); broker.kill(); sys.exit(0)

def kosh(code, timeout=120):
    f = os.path.join(tmp, "t_%d.kh" % int(time.time() * 1000000))
    open(f, "w").write('import "mqtt"\n' + code)
    r = subprocess.run([KOSH, f], cwd=ROOT, capture_output=True, text=True, timeout=timeout, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
    return r.stdout + r.stderr
PL = '{"tls": false, "allow_plaintext": true'
def cl(var, port, opts):
    return 'let %s = mqtt_client_opts("127.0.0.1", %d, %s)\n' % (var, port, opts)
PLAIN = lambda var, extra="": cl(var, P_PLAIN, PL + extra + "}")
TLSC = lambda var, port=None, extra="": cl(var, port or P_TLS, '{"username": "ann", "password": "s3cret", "ca_cert": "%s"%s}' % (L(good_c), extra))

# ------------------------------------------------------------------ fake brokers
class Fake:
    """A TCP server that runs handler(conn) for every connection (in a thread). accepts counts connections."""
    def __init__(self, handler):
        self.s = socket.socket(); self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(("127.0.0.1", 0)); self.s.listen(8); self.port = self.s.getsockname()[1]; self.s.settimeout(0.3)
        self.accepts = 0; self.stop = False; self.handler = handler
        threading.Thread(target=self.loop, daemon=True).start()
    def loop(self):
        while not self.stop:
            try: c, _ = self.s.accept()
            except OSError: continue
            self.accepts += 1
            threading.Thread(target=self.run, args=(c,), daemon=True).start()
    def run(self, c):
        try: self.handler(c)
        except Exception: pass
        finally:
            try: c.close()
            except Exception: pass
    def close(self): self.stop = True; self.s.close()

def read_connect(c):
    """reads and discards the CONNECT packet"""
    hdr = c.recv(1)
    rem, mult = 0, 1
    while True:
        d = c.recv(1)[0]; rem += (d & 127) * mult; mult *= 128
        if not d & 128: break
    got = b""
    while len(got) < rem: got += c.recv(rem - len(got))
    return got
CONNACK = b"\x20\x02\x00\x00"
def scripted(after):
    """fake broker: valid CONNACK, then `after(conn)`"""
    def h(c):
        read_connect(c); c.sendall(CONNACK); after(c)
    return h

# ================================================================== plain text policy
srv = Fake(lambda c: time.sleep(1))
out = kosh(cl("c", srv.port, '{"tls": false}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("tls:false without allow_plaintext is refused, with an explanation", out.split("\n")[0] == "false" and "plain-text" in out, out)
check("...and no connection was even attempted", srv.accepts == 0, srv.accepts)
out = kosh(cl("c", srv.port, '{"allow_plaintext": true}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("allow_plaintext alone does not turn TLS off (a TLS handshake is attempted and fails)", out.split("\n")[0] == "false" and "TLS" in out and "tls\": false" in out, out)
out = kosh(cl("c", P_PLAIN, "{}") + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("default (TLS) against a plain-text broker fails with a hint", out.split("\n")[0] == "false" and "plain text" in out, out)
srv.close()
out = kosh('print mqtt_client("a/b", 1883)\nprint mqtt_client("", 1883)\nprint mqtt_client("h", 0)\nprint mqtt_client("h", 70000)\nprint mqtt_client("h", 1.5)\nprint mqtt_client("h@x", 1883)\nprint mqtt_client_opts("h", 8883, {"password": 5})\nprint mqtt_client_opts("h", 8883, {"password": "a\\nb"})\n')
check("mqtt_client refuses bad hosts, ports and passwords", out.split().count("nil") == 8, out)
out = kosh('let c = mqtt_client_opts("h", 8883, {"username": "u", "password": "TOP-SECRET-PW"})\nprint c\n')
check("the client map does not contain the password", "TOP-SECRET-PW" not in out and "****" in out, out)

# ================================================================== real broker: messaging
out = kosh(PLAIN("a") + PLAIN("b") + 'print mqtt_connect(a)\nprint mqtt_connect(b)\nprint mqtt_subscribe(a, "t/#")\n'
           'print mqtt_publish_opts(b, "t/x", "hello", {"qos": 1})\nlet m = mqtt_receive(a, 3000)\nprint m["topic"] + "|" + m["payload"] + "|" + str(m["qos"]) + "|" + str(m["retain"])\n')
check("two clients (unique default ids): connect, subscribe, QoS 1 publish, receive", out.split("\n")[:5] == ["true", "true", "true", "true", "t/x|hello|1|false"], out)
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "q0/#")\nmqtt_publish(b, "q0/x", "zero")\nlet m = mqtt_receive(a, 3000)\nprint m["payload"] + " qos" + str(m["qos"])\n')
check("QoS 0 publish is delivered", out.strip() == "zero qos0", out)
payload_hex = bytes(range(256)).hex() * 4
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "bin")\nprint mqtt_publish_opts(b, "bin", "", {"hex": "%s", "qos": 1})\nlet m = mqtt_receive(a, 3000)\nprint m["payload_hex"] == "%s"\nprint m["payload_len"]\n' % (payload_hex, payload_hex))
check("a 1 KB binary payload containing every byte value (incl. NUL) round-trips exactly", out.split() == ["true", "true", "1024"], out)
big = "x" * 500000
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "big")\nlet s = "%s"\nprint mqtt_publish_opts(b, "big", s, {"qos": 1})\nlet m = mqtt_receive(a, 10000)\nprint m["payload_len"]\n' % big)
check("a 500 KB payload goes through", out.split() == ["true", "500000"], out[:200])
out = kosh(PLAIN("a", ', "max_packet": 1000') + 'mqtt_connect(a)\nlet s = "%s"\nprint mqtt_publish(a, "big", s)\n' % ("y" * 5000))
check("a payload over max_packet is refused client-side", out.strip().split("\n")[-1] == "false" and "max_packet" in out, out)
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "uni")\nmqtt_publish(b, "uni", "Salām دنیا ✓ 你好")\nlet m = mqtt_receive(a, 3000)\nprint m["payload"]\nmqtt_publish(b, "uni", "")\nlet e = mqtt_receive(a, 3000)\nprint "[" + e["payload"] + "] " + str(e["payload_len"])\n')
check("UTF-8 and empty payloads", out.split("\n")[0] == "Salām دنیا ✓ 你好" and out.split("\n")[1] == "[] 0", out)
out = kosh(PLAIN("b") + 'mqtt_connect(b)\nprint mqtt_publish_opts(b, "ret/topic", "kept", {"qos": 1, "retain": true})\n' + PLAIN("a") + 'mqtt_connect(a)\nmqtt_subscribe(a, "ret/#")\nlet m = mqtt_receive(a, 3000)\nprint m["payload"] + " " + str(m["retain"])\nmqtt_publish_opts(b, "ret/topic", "", {"qos": 1, "retain": true})\n')
check("a retained message is delivered to a later subscriber with retain=true", out.split("\n")[:2] == ["true", "kept true"], out)
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "w/+/temp")\nmqtt_subscribe(a, "all/#")\nmqtt_publish(b, "w/kitchen/temp", "1")\nmqtt_publish(b, "w/kitchen/hum", "2")\nmqtt_publish(b, "all/a/b/c", "3")\nlet m1 = mqtt_receive(a, 3000)\nlet m2 = mqtt_receive(a, 3000)\nlet m3 = mqtt_receive(a, 500)\nprint m1["topic"] + " " + m2["topic"]\nprint m3\n')
check("wildcards: + matches one level, # the rest; non-matching topics are not delivered", out.split("\n")[0] == "w/kitchen/temp all/a/b/c" and out.split("\n")[1] == "nil", out)
out = kosh(PLAIN("a") + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "un/x")\nprint mqtt_unsubscribe(a, "un/x")\nmqtt_publish(b, "un/x", "no")\nprint mqtt_receive(a, 500)\n')
check("unsubscribe stops delivery", out.split() == ["true", "nil"], out)
# QoS 2 publisher, QoS 1 subscription -> the broker downgrades
try:
    import paho.mqtt.client as paho
    def pub_qos2():
        time.sleep(1.0)
        c = paho.Client(paho.CallbackAPIVersion.VERSION2) if hasattr(paho, "CallbackAPIVersion") else paho.Client()
        c.connect("127.0.0.1", P_PLAIN); c.loop_start(); i = c.publish("q2/t", "from qos2", qos=2); i.wait_for_publish(); time.sleep(0.2); c.loop_stop()
    th = threading.Thread(target=pub_qos2); th.start()
    out = kosh(PLAIN("a") + 'mqtt_connect(a)\nmqtt_subscribe(a, "q2/t")\nlet m = mqtt_receive(a, 6000)\nprint m["payload"] + " " + str(m["qos"])\n')
    th.join()
    check("a QoS 2 publish reaches our QoS 1 subscription (downgraded by the broker)", out.strip() == "from qos2 1", out)
except ImportError:
    pass

# validation
for label, call in (
    ("publish topic with +", 'mqtt_publish(a, "a/+/b", "x")'), ("publish topic with #", 'mqtt_publish(a, "a/#", "x")'),
    ("empty publish topic", 'mqtt_publish(a, "", "x")'), ("qos 2 publish", 'mqtt_publish_opts(a, "t", "x", {"qos": 2})'),
    ("odd-length hex payload", 'mqtt_publish_opts(a, "t", "", {"hex": "abc"})'), ("non-hex payload", 'mqtt_publish_opts(a, "t", "", {"hex": "zz"})'),
    ("filter a/#/b", 'mqtt_subscribe(a, "a/#/b")'), ("filter a#", 'mqtt_subscribe(a, "a#")'), ("filter +a", 'mqtt_subscribe(a, "+a")'),
    ("filter a+", 'mqtt_subscribe(a, "a+")'), ("empty filter", 'mqtt_subscribe(a, "")'),
):
    out = kosh(PLAIN("a") + "mqtt_connect(a)\nprint " + call + "\n")
    check("refused before sending: " + label, out.strip().split("\n")[-1] == "false", out)
out = kosh(PLAIN("a") + 'mqtt_connect(a)\nprint mqtt_subscribe(a, "ok/+/x")\nprint mqtt_subscribe(a, "#")\nprint mqtt_subscribe(a, "+")\nprint mqtt_subscribe(a, "/")\n')
check("valid filters are accepted (ok/+/x, #, +, /)", out.split() == ["true"] * 4, out)

# lifecycle
out = kosh(PLAIN("a") + 'print mqtt_connect(a)\nprint mqtt_is_connected(a)\nprint mqtt_disconnect(a)\nprint mqtt_is_connected(a)\nprint mqtt_disconnect(a)\nprint mqtt_publish(a, "x", "reconnects automatically")\nprint mqtt_is_connected(a)\n')
check("disconnect is idempotent; the next call reconnects", out.split() == ["true", "true", "true", "false", "true", "true", "true"], out)
out = kosh("".join(cl("c%d" % i, P_PLAIN, PL + "}") + "mqtt_connect(c%d)\n" % i for i in range(16)) + cl("extra", P_PLAIN, PL + "}") + 'print mqtt_connect(extra)\nprint mqtt_last_error(extra)\nmqtt_disconnect(c0)\nprint mqtt_connect(extra)\n')
check("at most 16 connections; a freed slot can be reused", out.split("\n")[0] == "false" and "too many" in out.split("\n")[1] and out.split("\n")[2] == "true", out)

# ================================================================== TLS
out = kosh(cl("c", P_TLS, '{"username": "ann", "password": "s3cret"}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("TLS: a self-signed certificate is REFUSED by default", out.split("\n")[0] == "false" and "certificate verification failed" in out, out)
out = kosh(TLSC("c") + 'print mqtt_connect(c)\nprint mqtt_subscribe(c, "tls/t")\nprint mqtt_publish_opts(c, "tls/t", "secret", {"qos": 1})\nlet m = mqtt_receive(c, 3000)\nprint m["payload"]\n')
check("TLS + trusted CA + username/password: full round trip", out.split() == ["true", "true", "true", "secret"], out)
out = kosh(cl("c", P_TLS, '{"username": "ann", "password": "nope", "ca_cert": "%s"}' % L(good_c)) + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a wrong password is refused by the broker", out.split("\n")[0] == "false" and ("not authorized" in out or "bad user" in out), out)
out = kosh(cl("c", P_TLS, '{"ca_cert": "%s"}' % L(good_c)) + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("no credentials on an authenticated listener are refused", out.split("\n")[0] == "false", out)
out = kosh('let c = mqtt_client_opts("localhost", %d, {"ca_cert": "%s"})\nprint mqtt_connect(c)\nprint mqtt_last_error(c)\n' % (P_EXP, L(exp_c)))
check("an EXPIRED certificate is refused even when it is the trusted CA", out.split("\n")[0] == "false" and ("expired" in out.lower() or "verification failed" in out), out)
out = kosh(cl("c", P_WRONG, '{"ca_cert": "%s"}' % L(wrong_c)) + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a certificate for a DIFFERENT IP address is refused (host name / IP check)", out.split("\n")[0] == "false" and ("verification failed" in out), out)
out = kosh('let c = mqtt_client_opts("localhost", %d, {"ca_cert": "%s"})\nprint mqtt_connect(c)\nprint mqtt_last_error(c)\n' % (P_TLS, L(good_c)))
check("connecting by NAME 'localhost' to an IP-only certificate is refused", out.split("\n")[0] == "false" and "verification failed" in out, out)
out = kosh(cl("c", P_TLS, '{"ca_cert": "%s/does_not_exist.pem"}' % L(tmp)) + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a missing ca_cert file fails closed", out.split("\n")[0] == "false" and "CA certificate" in out, out)
other_c, _ = make_cert("other")
out = kosh(cl("c", P_TLS, '{"ca_cert": "%s"}' % L(other_c)) + 'print mqtt_connect(c)\n')
check("trusting some OTHER CA does not accept this server (ca_cert replaces the system store)", out.split("\n")[0] == "false", out)

# ================================================================== timeouts and keep-alive
silent = Fake(lambda c: time.sleep(30))
t0 = time.time()
out = kosh(cl("c", silent.port, '{"tls": false, "allow_plaintext": true, "timeout_s": 2}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a broker that never answers CONNECT: connect fails after about timeout_s", out.split("\n")[0] == "false" and "timed out" in out and time.time() - t0 < 10, (time.time() - t0, out))
silent.close()
closer = Fake(lambda c: None)
out = kosh(cl("c", closer.port, '{"tls": false, "allow_plaintext": true}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a broker that closes at once: connect fails cleanly", out.split("\n")[0] == "false" and ("closed" in out or "lost" in out), out)
closer.close()
def drip(c):
    read_connect(c)
    for b in CONNACK:
        time.sleep(1.2); c.sendall(bytes([b]))
srv = Fake(drip); t0 = time.time()
out = kosh(cl("c", srv.port, '{"tls": false, "allow_plaintext": true, "timeout_s": 2}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
check("a slow-drip broker (1 byte / 1.2 s) cannot hold the client beyond the total timeout", out.split("\n")[0] == "false" and time.time() - t0 < 8, (time.time() - t0, out))
srv.close()
out = kosh(PLAIN("a", ', "keepalive_s": 2') + PLAIN("b") + 'mqtt_connect(a)\nmqtt_connect(b)\nmqtt_subscribe(a, "ka")\nprint mqtt_receive(a, 6500)\nmqtt_publish(b, "ka", "still alive")\nlet m = mqtt_receive(a, 3000)\nprint m["payload"]\n')
check("keep-alive: a 2 s keep-alive survives 6.5 s of silence (pings are sent) and still receives", out.split("\n")[:2] == ["nil", "still alive"], out)
srv = Fake(scripted(lambda c: time.sleep(30))); t0 = time.time()
out = kosh(cl("c", srv.port, '{"tls": false, "allow_plaintext": true, "keepalive_s": 2}') + 'print mqtt_connect(c)\nlet r = mqtt_poll(c, 15000)\nprint r["ok"]\nprint r["error"]\nprint mqtt_is_connected(c)\n')
check("keep-alive: a broker that stops answering pings is detected (~3 s) and the connection is dropped", out.split("\n")[1] == "false" and "keep-alive" in out and out.split("\n")[3] == "false" and time.time() - t0 < 10, (time.time() - t0, out))
srv.close()

# ================================================================== hostile packets after a valid CONNACK
def hostile(label, raw, expect_sub=None):
    s = Fake(scripted(lambda c: (time.sleep(0.2), c.sendall(raw), time.sleep(1))))
    t0 = time.time()
    out = kosh(cl("c", s.port, '{"tls": false, "allow_plaintext": true, "timeout_s": 3, "max_packet": 4096}') + 'print mqtt_connect(c)\nlet r = mqtt_poll(c, 4000)\nprint r["ok"]\nprint r["error"]\nprint mqtt_is_connected(c)\n')
    s.close()
    lines = out.split("\n")
    good = lines[0] == "true" and lines[1] == "false" and (expect_sub is None or expect_sub in out) and lines[3] == "false" and time.time() - t0 < 12
    check("hostile broker: " + label + " -> error, no crash or hang", good, out)
def pub(topic=b"t", payload=b"", flags=0, pid=None):
    body = struct.pack(">H", len(topic)) + topic + (struct.pack(">H", pid) if pid is not None else b"") + payload
    rem = len(body); enc = b""
    while True:
        d = rem % 128; rem //= 128
        enc += bytes([d | (128 if rem else 0)])
        if not rem: break
    return bytes([0x30 | flags]) + enc + body
hostile("remaining length of 5 bytes", b"\x30\xff\xff\xff\xff\x7f", "remaining length")
hostile("PUBLISH QoS 2", pub(flags=4, pid=1), "QoS 2")
hostile("PUBLISH QoS 3", pub(flags=6, pid=1), "QoS 3")
hostile("PUBLISH with a topic longer than the packet", b"\x30\x04\x00\x20ab", "topic length")
hostile("PUBLISH with a NUL inside the topic", pub(topic=b"a\x00b"), "NUL")
hostile("PUBLISH with an empty topic", pub(topic=b""), "topic length")
hostile("QoS 1 PUBLISH without a packet id", b"\x32\x03\x00\x01t", "packet id")
hostile("a 1 MB packet while max_packet is 4096", b"\x30\x80\x80\x40", "max_packet")
hostile("unknown packet type 15", b"\xf0\x00", "unexpected packet")
hostile("a CONNECT packet from the broker", b"\x10\x00", "unexpected packet")
hostile("DISCONNECT from the broker", b"\xe0\x00", "closed the session")
hostile("a one-byte packet then EOF", b"\x30", None)
hostile("truncated PUBLISH then EOF", b"\x30\x10\x00\x01t", None)
s = Fake(scripted(lambda c: (c.recv(100), c.sendall(b"\x90\x03\x00\x01\x80"), time.sleep(1))))
out = kosh(cl("c", s.port, '{"tls": false, "allow_plaintext": true}') + 'mqtt_connect(c)\nprint mqtt_subscribe(c, "a/b")\n')
s.close()
check("a SUBACK that refuses (0x80) makes subscribe return false", "false" in out, out)
s = Fake(lambda c: (read_connect(c), c.sendall(b"\x20\x03\x00\x00\x00"), time.sleep(1)))
out = kosh(cl("c", s.port, '{"tls": false, "allow_plaintext": true}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
s.close()
check("a CONNACK of the wrong length is refused", out.split("\n")[0] == "false", out)
for rc, text in ((1, "3.1.1"), (2, "client id"), (3, "unavailable"), (4, "password"), (5, "not authorized"), (9, "unknown")):
    s = Fake(lambda c, rc=rc: (read_connect(c), c.sendall(bytes([0x20, 2, 0, rc])), time.sleep(1)))
    out = kosh(cl("c", s.port, '{"tls": false, "allow_plaintext": true}') + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
    s.close()
    check("CONNACK return code %d is reported (%s)" % (rc, text), out.split("\n")[0] == "false" and text in out, out)
# random garbage after CONNACK must never crash the client
rnd = random.Random(7)
bad_runs = 0
for i in range(25):
    blob = bytes(rnd.getrandbits(8) for _ in range(rnd.choice([1, 2, 5, 17, 64, 300])))
    s = Fake(scripted(lambda c, blob=blob: (time.sleep(0.1), c.sendall(blob), time.sleep(0.5))))
    out = kosh(cl("c", s.port, '{"tls": false, "allow_plaintext": true, "timeout_s": 2, "max_packet": 2048}') + 'print mqtt_connect(c)\nlet r = mqtt_poll(c, 1500)\nprint r["ok"]\n')
    s.close()
    if "AddressSanitizer" in out or "runtime error" in out or "Segmentation" in out: bad_runs += 1; print(out[:300])
check("25 random garbage streams after CONNACK: no crash, no sanitizer report", bad_runs == 0)

# TLS client against something that is not TLS
s = Fake(lambda c: (c.sendall(b"220 hello this is plain text\r\n"), time.sleep(1)))
out = kosh(cl("c", s.port, '{"ca_cert": "%s"}' % L(good_c)) + 'print mqtt_connect(c)\nprint mqtt_last_error(c)\n')
s.close()
check("TLS against a plain-text service fails with a clear message", out.split("\n")[0] == "false" and "TLS" in out, out)

broker.kill()
shutil.rmtree(tmp, ignore_errors=True)
print("  %d/%d passed   |   %d failed" % (passed, passed + failed, failed))
sys.exit(1 if failed else 0)
