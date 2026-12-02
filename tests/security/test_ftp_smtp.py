#!/usr/bin/env python3
"""Integration tests for the ftp and smtp packages against REAL servers (pyftpdlib, aiosmtpd) on 127.0.0.1.

    pip install pyftpdlib pyopenssl aiosmtpd cryptography
    python3 tests/security/test_ftp_smtp.py            (needs curl and openssl on PATH; run from anywhere)

Covers: TLS required by default (a plaintext server is refused), certificates verified (self-signed
refused, accepted only with ca_cert), upload / download / list / delete round trips incl. binary and
names with spaces, wrong password, atomic downloads, size cap, timeouts, no secrets in `ps`, header
injection and bad addresses in smtp, credentials in URLs, path traversal, message content received
by the server. Skips (exit 0) if a dependency is missing. Linux/macOS only (uses /proc and fork).
"""
import asyncio, os, shutil, signal, socket, subprocess, sys, tempfile, threading, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KOSH = os.environ.get("KOSH", os.path.join(ROOT, "kosh"))
passed = failed = 0

def check(name, cond, detail=""):
    global passed, failed
    if cond: passed += 1
    else:
        failed += 1
        print("  \u2717  FAIL  " + name + ("\n       " + str(detail)[:600] if detail != "" else ""))

for tool in ("curl", "openssl"):
    if not shutil.which(tool):
        print("SKIP: %s not found" % tool); sys.exit(0)
try:
    import pyftpdlib, OpenSSL, aiosmtpd  # noqa: F401
except Exception as e:
    print("SKIP: missing python package (%s)" % e); sys.exit(0)
if os.name == "nt":
    print("SKIP: POSIX only"); sys.exit(0)

tmp = tempfile.mkdtemp(prefix="kosh_ftpsmtp_")
procs = []

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p

def wait_port(port, secs=8):
    t0 = time.time()
    while time.time() - t0 < secs:
        try:
            socket.create_connection(("127.0.0.1", port), 0.3).close(); return True
        except OSError: time.sleep(0.1)
    return False

def kosh(code, timeout=120):
    f = os.path.join(tmp, "t_%d.kh" % int(time.time() * 1000000))
    open(f, "w").write(code)
    r = subprocess.run([KOSH, f], cwd=ROOT, capture_output=True, text=True, timeout=timeout)
    return (r.stdout + r.stderr)

# ---- certificate for 127.0.0.1 (self-signed; used both as server cert and as the CA the client trusts)
cert, key = os.path.join(tmp, "cert.pem"), os.path.join(tmp, "key.pem")
subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert, "-days", "2",
                "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1"], capture_output=True, check=True)

# ---- FTP servers (plain and explicit-TLS), serving tmp/ftp
ftp_root = os.path.join(tmp, "ftp"); os.makedirs(ftp_root)
FTP_SRC = '''
import sys
from pyftpdlib.authorizers import DummyAuthorizer
from pyftpdlib.handlers import FTPHandler, TLS_FTPHandler
from pyftpdlib.servers import FTPServer
root, port, tls, cert, key, pasv = sys.argv[1], int(sys.argv[2]), sys.argv[3] == "tls", sys.argv[4], sys.argv[5], int(sys.argv[6])
a = DummyAuthorizer(); a.add_user("ann", "s3cret", root, perm="elradfmwMT")
H = TLS_FTPHandler if tls else FTPHandler
if tls:
    H.certfile = cert; H.keyfile = key; H.tls_control_required = True; H.tls_data_required = True
H.authorizer = a; H.passive_ports = range(pasv, pasv + 40)
FTPServer(("127.0.0.1", port), H).serve_forever()
'''
open(os.path.join(tmp, "ftpsrv.py"), "w").write(FTP_SRC)
def start_ftp(tls, pasv):
    port = free_port()
    p = subprocess.Popen([sys.executable, os.path.join(tmp, "ftpsrv.py"), ftp_root, str(port), "tls" if tls else "plain", cert, key, str(pasv)],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    assert wait_port(port), "ftp server did not start"
    return port
ftp_plain = start_ftp(False, 31000)
ftp_tls = start_ftp(True, 31100)

PRE_FTP = 'import "ftp"\n'
def client(port, extra=""):
    return 'let c = ftp_client_opts("127.0.0.1", "ann", "s3cret", {"port": %d%s})\n' % (port, extra)

local = os.path.join(tmp, "local.txt"); open(local, "w").write("hello ftp")
binf = os.path.join(tmp, "blob.bin"); data = bytes(range(256)) * 4096     # 1 MB with NUL bytes
open(binf, "wb").write(data)
L = lambda p: p.replace("\\", "/")

# -------------------------------------------------------------------------------- FTP: TLS defaults
out = kosh(PRE_FTP + client(ftp_plain) + 'print ftp_upload(c, "%s", "/tls_default.txt")\n' % L(local))
check("ftp: default REQUIRES TLS - a plaintext server is refused", "false" in out.split("\n")[-2:] + [out] and not os.path.exists(os.path.join(ftp_root, "tls_default.txt")), out)
out = kosh(PRE_FTP + client(ftp_plain, ', "allow_plaintext": true') + 'print ftp_upload(c, "%s", "/plain_ok.txt")\n' % L(local))
check("ftp: allow_plaintext lets a plain server work", out.strip().endswith("true") and open(os.path.join(ftp_root, "plain_ok.txt")).read() == "hello ftp", out)
out = kosh(PRE_FTP + client(ftp_tls) + 'print ftp_upload(c, "%s", "/selfsigned.txt")\n' % L(local))
check("ftp: a self-signed certificate is REFUSED by default", "false" in out and not os.path.exists(os.path.join(ftp_root, "selfsigned.txt")) and ("certificate" in out.lower() or "ssl" in out.lower()), out)
out = kosh(PRE_FTP + client(ftp_tls, ', "ca_cert": "%s"' % L(cert)) + 'print ftp_upload(c, "%s", "/tls_ok.txt")\n' % L(local))
check("ftp: the same server works over TLS once its CA is trusted (ca_cert)", out.strip().endswith("true") and os.path.exists(os.path.join(ftp_root, "tls_ok.txt")), out)

# -------------------------------------------------------------------------------- FTP: operations (over TLS)
T = client(ftp_tls, ', "ca_cert": "%s"' % L(cert))
dl = os.path.join(tmp, "dl.bin")
out = kosh(PRE_FTP + T + 'print ftp_upload(c, "%s", "/big file.bin")\nprint ftp_download(c, "/big file.bin", "%s")\n' % (L(binf), L(dl)))
check("ftp: 1 MB binary upload (name with a space) and download", out.split() == ["true", "true"] and open(dl, "rb").read() == data and open(os.path.join(ftp_root, "big file.bin"), "rb").read() == data, out)
out = kosh(PRE_FTP + T + 'print ftp_list(c, "/")\n')
check("ftp: list returns the names", "big file.bin" in out and "tls_ok.txt" in out, out)
out = kosh(PRE_FTP + T + 'print ftp_download(c, "/tls_ok.txt", "%s")\n' % L(dl))
check("ftp: an existing local file is not overwritten by default", "false" in out and open(dl, "rb").read() == data, out)
out = kosh(PRE_FTP + client(ftp_tls, ', "ca_cert": "%s", "overwrite": true' % L(cert)) + 'print ftp_download(c, "/tls_ok.txt", "%s")\n' % L(dl))
check("ftp: overwrite: true replaces it", out.strip().endswith("true") and open(dl).read() == "hello ftp", out)
out = kosh(PRE_FTP + T + 'print ftp_delete(c, "/", "tls_ok.txt")\nprint ftp_list(c, "/")\n')
check("ftp: delete removes the file", out.split("\n")[0] == "true" and "tls_ok.txt" not in out.split("\n", 1)[1] and not os.path.exists(os.path.join(ftp_root, "tls_ok.txt")), out)

# -------------------------------------------------------------------------------- FTP: failures
out = kosh(PRE_FTP + 'let c = ftp_client_opts("127.0.0.1", "ann", "WRONG", {"port": %d, "ca_cert": "%s"})\nprint ftp_upload(c, "%s", "/x.txt")\n' % (ftp_tls, L(cert), L(local)))
check("ftp: wrong password fails", "false" in out and "530" in out or "denied" in out.lower(), out)
nofile = os.path.join(tmp, "nope.bin")
before = set(os.listdir(tmp))
out = kosh(PRE_FTP + T + 'print ftp_download(c, "/does_not_exist.txt", "%s")\n' % L(nofile))
check("ftp: downloading a missing file fails and leaves NO partial local file", "false" in out and not os.path.exists(nofile) and not [f for f in os.listdir(tmp) if ".part-" in f], out)
out = kosh(PRE_FTP + T + 'print ftp_upload(c, "%s", "/x.txt")\n' % L(os.path.join(tmp, "missing_local.txt")))
check("ftp: uploading a missing local file fails cleanly", "false" in out and "does not exist" in out, out)
out = kosh(PRE_FTP + client(ftp_tls, ', "ca_cert": "%s", "max_bytes": 1000' % L(cert)) + 'print ftp_download(c, "/big file.bin", "%s")\n' % L(os.path.join(tmp, "capped.bin")))
check("ftp: max_bytes stops a too-large download and leaves no file", "false" in out and not os.path.exists(os.path.join(tmp, "capped.bin")) and not [f for f in os.listdir(tmp) if ".part-" in f], out)
for label, code in (
    ("credentials in the URL host", 'print _curl_ftp("list", "ftp://ann:s3cret@127.0.0.1:%d/", nil, nil, nil, {})' % ftp_tls),
    ("a non-ftp scheme (file://)", 'print _curl_ftp("download", "file:///etc/passwd", nil, nil, "%s", {})' % L(os.path.join(tmp, "pw.txt"))),
    ("http scheme", 'print _curl_ftp("list", "http://127.0.0.1/", nil, nil, nil, {})'),
    ("a space in the URL", 'print _curl_ftp("list", "ftp://127.0.0.1/a b/", nil, nil, nil, {})'),
    ("control characters in the URL", 'print _curl_ftp("list", "ftp://127.0.0.1/a\\r\\nDELE x/", nil, nil, nil, {})'),
    ("a colon in the user name", 'print _curl_ftp("list", "ftp://127.0.0.1/", "a:b", "p", nil, {})'),
    ("a CR/LF in the password", 'print _curl_ftp("list", "ftp://127.0.0.1/", "a", "p\\r\\nQUIT", nil, {})'),
    ("delete with a leading dash", 'print _curl_ftp("delete", "ftp://127.0.0.1/", nil, nil, "-rf", {})'),
    ("an unknown operation", 'print _curl_ftp("chmod", "ftp://127.0.0.1/x", nil, nil, nil, {})'),
    ("a bad timeout option", 'print _curl_ftp("list", "ftp://127.0.0.1/", nil, nil, nil, {"timeout_s": -5})'),
):
    out = kosh(code + "\n")
    check("ftp native refuses: " + label, '"ok": false' in out and not os.path.exists(os.path.join(tmp, "pw.txt")), out)
for label, path in (("..", "/../etc/passwd"), ("embedded newline", "/a\\nb")):
    out = kosh(PRE_FTP + T + 'print ftp_upload(c, "%s", "%s")\n' % (L(local), path))
    check("ftp package refuses a remote path with " + label, "false" in out and "invalid remote path" in out, out)
for label, expr in (("host with a slash", 'ftp_client("a/b", "u", "p")'), ("host with a space", 'ftp_client("a b", "u", "p")'),
                    ("empty host", 'ftp_client("", "u", "p")'), ("bad scheme", 'ftp_client_opts("h", "u", "p", {"scheme": "http"})'),
                    ("bad port", 'ftp_client_opts("h", "u", "p", {"port": 70000})'), ("colon in user", 'ftp_client("h", "a:b", "p")')):
    out = kosh(PRE_FTP + "print " + expr + "\n")
    check("ftp_client refuses: " + label, out.strip().endswith("nil"), out)
out = kosh(PRE_FTP + 'let c = ftp_client("example.com", "ann", "TOPSECRET-PW")\nprint c\n')
check("the client map does not contain the password", "TOPSECRET-PW" not in out and "****" in out, out)

# -------------------------------------------------------------------------------- FTP: password never on argv; timeouts
stall_port = free_port()
def stall_server():
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("127.0.0.1", stall_port)); s.listen(5)
    s.settimeout(30)
    conns = []
    try:
        while True:
            c, _ = s.accept(); c.sendall(b"220 stalled\r\n"); conns.append(c)      # greets, then never answers
    except Exception: pass
threading.Thread(target=stall_server, daemon=True).start()
time.sleep(0.3)
secret = "PWD-%d-ZZ" % os.getpid()
f = os.path.join(tmp, "ps.kh")
open(f, "w").write(PRE_FTP + 'let c = ftp_client_opts("127.0.0.1", "ann%s", "%s", {"port": %d, "allow_plaintext": true, "timeout_s": 6})\nprint ftp_list(c, "/")\n' % ("", secret, stall_port))
t0 = time.time()
p = subprocess.Popen([KOSH, f], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
seen_curl, leaked = False, False
while p.poll() is None and time.time() - t0 < 20:
    for pid in os.listdir("/proc"):
        if pid.isdigit():
            try:
                cmd = open("/proc/%s/cmdline" % pid, "rb").read().replace(b"\0", b" ").decode("latin1")
                env = ""
            except Exception: continue
            if "curl" in cmd and "-q" in cmd: seen_curl = True
            if secret in cmd: leaked = True
    time.sleep(0.15)
o, e = p.communicate()
took = time.time() - t0
check("ftp: a curl process was running while we looked (the check is meaningful)", seen_curl)
check("ftp: the password never appears on any command line (ps)", not leaked)
check("ftp: a stalled server is cut off by the timeout (6 s + slack), not left hanging", took < 20 and "false" in (o + e).lower() or "nil" in (o + e), (took, o + e))

# -------------------------------------------------------------------------------- SMTP servers
received = []
from aiosmtpd.controller import Controller
from aiosmtpd.smtp import AuthResult, LoginPassword
import ssl as _ssl
class Handler:
    async def handle_DATA(self, server, session, envelope):
        received.append({"from": envelope.mail_from, "rcpt": list(envelope.rcpt_tos), "data": envelope.content.decode("utf8", "replace"),
                         "tls": session.ssl is not None or bool(getattr(session, "_tls", False))})
        return "250 OK"
def authenticator(server, session, envelope, mechanism, auth_data):
    ok = isinstance(auth_data, LoginPassword) and auth_data.login == b"ann@example.com" and auth_data.password == b"app-pw"
    return AuthResult(success=ok, handled=True)
ctx = _ssl.SSLContext(_ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(cert, key)
smtp_plain_port, smtp_tls_port = free_port(), free_port()
c1 = Controller(Handler(), hostname="127.0.0.1", port=smtp_plain_port, authenticator=authenticator, auth_required=False, auth_require_tls=False)
c2 = Controller(Handler(), hostname="127.0.0.1", port=smtp_tls_port, tls_context=ctx, require_starttls=True, authenticator=authenticator, auth_required=True)
c1.start(); c2.start()
PRE_S = 'import "smtp"\n'
def scfg(port, extra="", user="ann@example.com", pw="app-pw"):
    return 'let cfg = smtp_config_opts("127.0.0.1", %d, "%s", "%s", {%s})\n' % (port, user, pw, extra)
CA = '"ca_cert": "%s"' % L(cert)

received.clear()
out = kosh(PRE_S + scfg(smtp_plain_port) + 'print send_email(cfg, "bob@example.org", "Hello", "Hi Bob")\n')
check("smtp: default REQUIRES STARTTLS - a server without it is refused, nothing delivered", "false" in out and not received, out)
out = kosh(PRE_S + scfg(smtp_plain_port, '"allow_plaintext": true') + 'print send_email(cfg, "bob@example.org", "Hello", "Hi Bob")\n')
check("smtp: allow_plaintext delivers to a plain server", out.strip().endswith("true") and len(received) == 1, out)
m = received[0] if received else {"data": "", "rcpt": [], "from": ""}
check("smtp: envelope sender and recipient are right", m["from"] == "ann@example.com" and m["rcpt"] == ["bob@example.org"], m)
check("smtp: message has the From / To / Subject headers", "From: ann@example.com" in m["data"] and "To: bob@example.org" in m["data"] and "Subject: Hello" in m["data"], m["data"])
import base64, email
msg = email.message_from_string(m["data"])
check("smtp: the body round-trips", msg.get_payload(decode=True) == b"Hi Bob", msg.get_payload())

received.clear()
out = kosh(PRE_S + scfg(smtp_tls_port) + 'print send_email(cfg, "bob@example.org", "Self signed", "x")\n')
check("smtp: a self-signed certificate is REFUSED by default", "false" in out and not received, out)
out = kosh(PRE_S + scfg(smtp_tls_port, CA) + 'print send_email(cfg, "bob@example.org", "Over TLS", "secret body")\n')
check("smtp: STARTTLS + trusted CA + authentication delivers", out.strip().endswith("true") and len(received) == 1, out)
out = kosh(PRE_S + scfg(smtp_tls_port, CA, pw="wrong") + 'print send_email(cfg, "bob@example.org", "x", "y")\n')
check("smtp: a wrong password is rejected by the server (false)", "false" in out and len(received) == 1, out)

# UTF-8 body and subject
received.clear()
out = kosh(PRE_S + scfg(smtp_tls_port, CA) + 'print send_email(cfg, "bob@example.org", "Salām دنیا ✓", "اردو: مرحبا 你好\\nline two")\n')
msg = email.message_from_string(received[0]["data"]) if received else None
from email.header import decode_header, make_header
subj = msg["Subject"] if msg is not None else None
check("smtp: a non-ASCII subject is RFC 2047 encoded and decodes back", subj is not None and str(make_header(decode_header(subj))) == "Salām دنیا ✓", (out, received[:1]))
check("smtp: a UTF-8 body round-trips byte for byte", msg is not None and msg.get_payload(decode=True).decode("utf8") == "اردو: مرحبا 你好\nline two", received[:1])
check("smtp: the body lines are at most 76 characters (base64 wrapped)", msg is not None and all(len(l) <= 76 for l in msg.get_payload().splitlines()))
received.clear()
long_body = "x" * 100000
out = kosh(PRE_S + scfg(smtp_tls_port, CA) + 'let big = "%s"\nprint send_email(cfg, "bob@example.org", "big", big)\n' % long_body)
msg = email.message_from_string(received[0]["data"]) if received else None
check("smtp: a 100 KB body arrives complete", msg is not None and msg.get_payload(decode=True) == long_body.encode(), len(received))

# header injection and address checks
received.clear()
inj = (
    ("recipient with CRLF + Bcc", 'send_email(cfg, "bob@example.org\\r\\nBcc: spam@evil.test", "s", "b")'),
    ("recipient with LF", 'send_email(cfg, "bob@example.org\\nBcc: x@y.zz", "s", "b")'),
    ("subject with CRLF", 'send_email(cfg, "bob@example.org", "hi\\r\\nBcc: spam@evil.test", "b")'),
    ("sender with CRLF", 'send_email_from(cfg, "a@b.cc\\r\\nX: y", ["bob@example.org"], "s", "b", {})'),
    ("recipient with a space", 'send_email(cfg, "bob @example.org", "s", "b")'),
    ("recipient with angle brackets", 'send_email(cfg, "<bob@example.org>", "s", "b")'),
    ("recipient with a comma list", 'send_email(cfg, "a@b.cc,c@d.ee", "s", "b")'),
    ("recipient with two @", 'send_email(cfg, "a@b@c.dd", "s", "b")'),
    ("recipient starting with a dash", 'send_email(cfg, "-oProgram@x.yy", "s", "b")'),
    ("empty recipient list", 'send_email_from(cfg, "ann@example.com", [], "s", "b", {})'),
    ("non-string subject", 'send_email(cfg, "bob@example.org", 5, "b")'),
)
for label, call in inj:
    out = kosh(PRE_S + scfg(smtp_tls_port, CA) + "print " + call + "\n")
    check("smtp refuses: " + label, out.strip().split("\n")[-1] == "false", out)
check("smtp: none of the refused messages reached the server", not received, received)
out = kosh(PRE_S + 'print smtp_config("h/x", 25, "u", "p")\nprint smtp_config("h", 70000, "u", "p")\nprint smtp_config("a@b", 25, "u", "p")\n')
check("smtp_config refuses bad host / port", out.split().count("nil") == 3, out)
out = kosh(PRE_S + 'let c = smtp_config("smtp.example.com", 587, "a@b.cc", "TOPSECRET-PW")\nprint c\n')
check("the smtp config map does not contain the password", "TOPSECRET-PW" not in out and "****" in out, out)
out = kosh('print _curl_smtp("smtp://u:p@127.0.0.1:25/", nil, nil, "a@b.cc", ["c@d.ee"], "msg", {})\nprint _curl_smtp("http://127.0.0.1/", nil, nil, "a@b.cc", ["c@d.ee"], "msg", {})\nprint _curl_smtp("smtp://127.0.0.1:25/", nil, nil, "a@b.cc", ["c@d.ee"], "", {})\n')
check("smtp native refuses credentials in the URL, a non-smtp scheme and an empty message", out.count('"ok": false') == 3, out)

c1.stop(); c2.stop()
for p in procs:
    try: p.kill()
    except Exception: pass
shutil.rmtree(tmp, ignore_errors=True)
print("  %d/%d passed   |   %d failed" % (passed, passed + failed, failed))
sys.exit(1 if failed else 0)
