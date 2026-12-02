#!/usr/bin/env python3
"""Integration tests for the ssh_client package against a REAL sshd (a private instance on 127.0.0.1).

    python3 tests/security/test_ssh.py        (needs sshd, ssh and ssh-keygen; Linux/macOS)

Checks key authentication, exit codes, stdin, quoting (ssh_exec_args vs string concatenation), host key
verification (unknown host refused, accept_new, CHANGED key refused), no password login, no option
injection through host/user, timeouts, output cap, and that the identity/known_hosts never go through a shell.
Skips (exit 0) if sshd is not available.
"""
import os, shutil, signal, socket, subprocess, sys, tempfile, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KOSH = os.environ.get("KOSH", os.path.join(ROOT, "kosh"))
passed = failed = 0
def check(name, cond, detail=""):
    global passed, failed
    if cond: passed += 1
    else:
        failed += 1
        print("  \u2717  FAIL  " + name + ("\n       " + str(detail)[:600] if detail != "" else ""))

SSHD = shutil.which("sshd") or ("/usr/sbin/sshd" if os.path.exists("/usr/sbin/sshd") else None)
if not SSHD or not shutil.which("ssh") or not shutil.which("ssh-keygen") or os.name == "nt":
    print("SKIP: sshd / ssh / ssh-keygen not available"); sys.exit(0)

tmp = tempfile.mkdtemp(prefix="kosh_ssh_")
os.chmod(tmp, 0o755)
def keygen(path, comment="k"):
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", comment, "-f", path], check=True)
host_key, user_key, other_key = (os.path.join(tmp, n) for n in ("host_key", "user_key", "other_key"))
for k in (host_key, user_key, other_key): keygen(k)
authorized = os.path.join(tmp, "authorized_keys")
shutil.copy(user_key + ".pub", authorized); os.chmod(authorized, 0o600)
me = os.environ.get("USER") or subprocess.run(["id", "-un"], capture_output=True, text=True).stdout.strip()
s = socket.socket(); s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]; s.close()
cfg = os.path.join(tmp, "sshd_config")
open(cfg, "w").write("""Port %d
ListenAddress 127.0.0.1
HostKey %s
PidFile %s/sshd.pid
AuthorizedKeysFile %s
PasswordAuthentication no
KbdInteractiveAuthentication no
PubkeyAuthentication yes
PermitRootLogin yes
StrictModes no
UsePAM no
LogLevel ERROR
""" % (port, host_key, tmp, authorized))
os.makedirs("/run/sshd", exist_ok=True)
sshd = subprocess.Popen([SSHD, "-D", "-e", "-f", cfg], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t0 = time.time()
while time.time() - t0 < 8:
    try: socket.create_connection(("127.0.0.1", port), 0.3).close(); break
    except OSError: time.sleep(0.1)
else:
    print("SKIP: could not start a private sshd"); sshd.kill(); sys.exit(0)

known = os.path.join(tmp, "known_hosts")
hostpub = open(host_key + ".pub").read().split()
open(known, "w").write("[127.0.0.1]:%d %s %s\n" % (port, hostpub[0], hostpub[1]))
L = lambda p: p.replace("\\", "/")
def kosh(code, timeout=90):
    f = os.path.join(tmp, "t_%d.kh" % int(time.time() * 1000000))
    open(f, "w").write(code)
    r = subprocess.run([KOSH, f], cwd=ROOT, capture_output=True, text=True, timeout=timeout)
    return r.stdout + r.stderr
PRE = 'import "ssh_client"\n'
def client(extra="", ident=user_key, kh=known):
    return 'let c = ssh_client_opts("127.0.0.1", "%s", {"port": %d, "identity": "%s", "known_hosts": "%s"%s})\n' % (me, port, L(ident), L(kh), extra)

try:
    out = kosh(PRE + client() + 'print ssh_exec(c, "echo hello; echo err 1>&2")\n')
    check("key authentication + a command runs and its stdout comes back", out.strip() == "hello", out)
    out = kosh(PRE + client() + 'let r = ssh_run(c, "echo out; echo err 1>&2; exit 7")\nprint r["exit_code"]\nprint r["ok"]\nprint r["stdout"]\nprint r["stderr"]\n')
    check("ssh_run returns the remote exit code, stdout and stderr", out.split() == ["7", "false", "out", "err"], out)
    out = kosh(PRE + client() + 'print ssh_exec(c, "false")\n')
    check("ssh_exec is nil when the remote command fails", out.strip().endswith("nil") and "status 1" in out, out)
    out = kosh(PRE + client(', "stdin": "from kosh"') + 'print ssh_exec(c, "cat")\n')
    check("stdin text reaches the remote command", out.strip() == "from kosh", out)
    # quoting
    marker = os.path.join(tmp, "INJECTED")
    out = kosh(PRE + client() + 'print ssh_exec_args(c, ["echo", "a b", "$(touch %s)", "x; touch %s", "it\'s"])\n' % (L(marker), L(marker)))
    check("ssh_exec_args: spaces, $(...), ; and quotes are passed as DATA", "a b $(touch" in out and "it's" in out and not os.path.exists(marker), out)
    out = kosh(PRE + client() + 'print ssh_exec(c, "echo x; touch %s")\n' % L(marker))
    check("control: the same text concatenated into the command string DOES run (why ssh_exec_args exists)", os.path.exists(marker), out)
    os.remove(marker)
    out = kosh(PRE + client() + 'print ssh_quote("a\'b")\n')
    check("ssh_quote escapes a single quote POSIX-style", out.strip() == "'a'\\''b'", out)

    # host key verification
    out = kosh(PRE + client(kh=os.path.join(tmp, "empty_known_hosts")) + 'print ssh_exec(c, "echo hi")\n')
    check("an UNKNOWN host key is refused (strict checking)", out.strip().endswith("nil") and "host key" in out.lower() and "strict" in out.lower(), out)
    nk = os.path.join(tmp, "new_known"); open(nk, "w").close()
    out = kosh(PRE + client(', "accept_new": true', kh=nk) + 'print ssh_exec(c, "echo hi")\n')
    check("accept_new trusts an unknown host the first time", out.strip() == "hi" and "ssh-ed25519" in open(nk).read(), out)
    out = kosh(PRE + client(', "accept_new": true', kh=nk) + 'print ssh_exec(c, "echo again")\n')
    check("...and that stored key is then checked normally", out.strip() == "again", out)
    pubs = open(other_key + ".pub").read().split()
    bad = os.path.join(tmp, "bad_known"); open(bad, "w").write("[127.0.0.1]:%d %s %s\n" % (port, pubs[0], pubs[1]))
    out = kosh(PRE + client(', "accept_new": true', kh=bad) + 'print ssh_exec(c, "echo hi")\n')
    check("a CHANGED host key is refused even with accept_new", out.strip().endswith("nil") and "hi" not in out.split("\n")[-2:] , out)

    # authentication
    out = kosh(PRE + client(ident=other_key) + 'print ssh_exec(c, "echo hi")\n')
    check("an unauthorised key is rejected", out.strip().endswith("nil") and "Permission denied" in out, out)
    out = kosh(PRE + 'let c = ssh_client("127.0.0.1", "%s", "my-password")\nprint c\n' % me)
    check("a password argument is reported as unsupported", "not supported" in out, out)
    out = kosh(PRE + 'let c = ssh_client_opts("127.0.0.1", "%s", {"port": %d, "known_hosts": "%s", "identity": "%s/nonexistent"})\nprint ssh_exec(c, "echo hi")\n' % (me, port, L(known), L(tmp)))
    check("it never prompts for a password (fails at once with a missing key)", out.strip().endswith("nil"), out)

    # validation
    for label, expr in (("host starting with -", 'ssh_client_opts("-oProxyCommand=touch /tmp/x", "u", {})'),
                        ("host with a space", 'ssh_client_opts("a b", "u", {})'),
                        ("host with a slash", 'ssh_client_opts("a/b", "u", {})'),
                        ("user starting with -", 'ssh_client_opts("h", "-oFoo", {})'),
                        ("user with a space", 'ssh_client_opts("h", "a b", {})'),
                        ("empty host", 'ssh_client_opts("", "u", {})'),
                        ("bad port", 'ssh_client_opts("h", "u", {"port": 0})')):
        out = kosh(PRE + "print " + expr + "\n")
        check("ssh_client_opts refuses: " + label, out.strip().endswith("nil"), out)
    for label, call in (("host that is an ssh option", '_ssh_exec("-oProxyCommand=id", 22, "u", nil, "id", {})'),
                        ("user that is an ssh option", '_ssh_exec("127.0.0.1", 22, "-oProxyCommand=id", nil, "id", {})'),
                        ("empty command", '_ssh_exec("127.0.0.1", 22, "u", nil, "", {})'),
                        ("port 70000", '_ssh_exec("127.0.0.1", 70000, "u", nil, "id", {})'),
                        ("bad timeout", '_ssh_exec("127.0.0.1", 22, "u", nil, "id", {"timeout_s": 0})')):
        out = kosh("print " + call + "\n")
        check("_ssh_exec native refuses: " + label, '"ok": false' in out, out)

    # limits
    t0 = time.time()
    out = kosh(PRE + client(', "timeout_s": 3') + 'print ssh_exec(c, "sleep 30; echo late")\n')
    check("a hanging command is stopped by timeout_s", time.time() - t0 < 15 and "late" not in out, (time.time() - t0, out))
    out = kosh(PRE + client(', "max_bytes": 1000') + 'print ssh_exec(c, "head -c 100000 /dev/zero | tr \\"\\\\0\\" a")\n')
    check("output over max_bytes is refused, not buffered without limit", out.strip().endswith("nil") and "larger than" in out, out[:200])
    out = kosh(PRE + client() + 'let r = ssh_run(c, "printf \'%s\' $(seq 1 50000)")\nprint len(r["stdout"]) > 100000\n')
    check("a large (about 290 KB) output below the cap arrives complete", out.strip() == "true", out[:200])
    # the private key path never becomes part of a shell command (spaces, quotes)
    spaced = os.path.join(tmp, "dir with space"); os.makedirs(spaced)
    shutil.copy(user_key, os.path.join(spaced, "k 'x'")); os.chmod(os.path.join(spaced, "k 'x'"), 0o600)
    out = kosh(PRE + 'let c = ssh_client_opts("127.0.0.1", "%s", {"port": %d, "identity": "%s", "known_hosts": "%s"})\nprint ssh_exec(c, "echo spaced")\n' % (me, port, L(os.path.join(spaced, "k 'x'")), L(known)))
    check("an identity path with spaces and quotes works (no shell on this side)", out.strip() == "spaced", out)
finally:
    sshd.kill()
    shutil.rmtree(tmp, ignore_errors=True)
print("  %d/%d passed   |   %d failed" % (passed, passed + failed, failed))
sys.exit(1 if failed else 0)
