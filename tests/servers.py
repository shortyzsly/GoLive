"""Throwaway certificates and a local TLS server for the tests."""
import fcntl
import os
import pathlib
import socket
import ssl
import subprocess
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
CERTS = ROOT / "build/test-certs"
NAMES = ["*.twitch.tv", "*.googleapis.com", "live.example", "*.global-contribute.live-video.net", "*.youtube.com"]


def _openssl(*args):
    subprocess.run(["openssl", *map(str, args)], check=True, capture_output=True, cwd=CERTS)


def _once(name, make, days=10):
    """Test suites run side by side: only one makes a file, and stale ones are replaced."""
    CERTS.mkdir(parents=True, exist_ok=True)
    with open(CERTS / "lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        path = CERTS / name
        if not path.exists() or time.time() - path.stat().st_mtime > days * 86400:
            make()
    return path


def _make_certs():
    for ca in ("ca", "otherca"):
        _openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{ca}.key", "-out", f"{ca}.pem",
                 "-days", "30", "-subj", f"/CN={ca}")
    for name, ca, hosts, days in (("good", "ca", NAMES, 20), ("wronghost", "ca", ["elsewhere.example"], 20),
                                  ("expired", "ca", NAMES, -1), ("untrusted", "otherca", NAMES, 20)):
        (CERTS / f"{name}.ext").write_text("subjectAltName=" + ",".join("DNS:" + h for h in hosts))
        _openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{name}.key", "-out", f"{name}.csr",
                 "-subj", "/CN=test")
        when = ["-days", days]
        if days < 0:
            when = ["-not_before", "20200101000000Z", "-not_after", "20210101000000Z"]
        _openssl("x509", "-req", "-in", f"{name}.csr", "-CA", f"{ca}.pem", "-CAkey", f"{ca}.key",
                 "-CAcreateserial", "-out", f"{name}.pem", "-extfile", f"{name}.ext", *when)
    (CERTS / "done").touch()


def clip():
    """Ten seconds of 1080p60 with sound."""
    def make():
        part = CERTS / "part.flv"
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=s=1920x1080:r=60:d=10",
                        "-f", "lavfi", "-i", "sine=r=48000:d=10", "-c:v", "libx264", "-preset", "ultrafast",
                        "-b:v", "6M", "-g", "120", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(part)], check=True)
        part.rename(CERTS / "clip.flv")
    return _once("clip.flv", make, 3650)


def relay(conn, port):
    """Pass a decrypted connection on to ffmpeg, which cannot serve RTMPS itself."""
    for _ in range(100):
        try:
            back = socket.create_connection(("127.0.0.1", port))
            break
        except OSError:
            time.sleep(0.05)

    def pump(src, dst):
        try:
            while (d := src.recv(65536)):
                dst.sendall(d)
        except (OSError, ssl.SSLError):
            pass
        try:
            dst.shutdown(socket.SHUT_WR)
        except OSError:
            pass
    t = threading.Thread(target=pump, args=(back, conn), daemon=True)
    t.start()
    pump(conn, back)
    t.join(5)


def saved_text(folder):
    """What GoLive saved in this folder, decrypted."""
    return subprocess.run([str(ROOT / "build/host/store_cli"), str(folder)], capture_output=True, text=True, check=True).stdout


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def client_env(server, **extra):
    """Only test builds read these."""
    env = dict(os.environ, GOLIVE_TEST_CA=str(CERTS / "ca.pem"), **extra)
    if server:
        env["GOLIVE_TEST_PORT"] = str(server.port)
    return env


class TlsServer:
    """Runs handle(conn) in a thread for each connection that completes TLS."""

    def __init__(self, handle, cert="good"):
        _once("done", _make_certs)
        self.handle = handle
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.load_cert_chain(CERTS / f"{cert}.pem", CERTS / f"{cert}.key")
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.threads = []

    def _one(self, raw):
        try:
            with self.context.wrap_socket(raw, server_side=True) as conn:
                self.handle(conn)
        except OSError:
            raw.close()

    def _accept(self):
        while True:
            try:
                raw, _ = self.listener.accept()
            except OSError:
                return
            t = threading.Thread(target=self._one, args=(raw,), daemon=True)
            self.threads.append(t)
            t.start()

    def __enter__(self):
        threading.Thread(target=self._accept, daemon=True).start()
        return self

    def __exit__(self, *_):
        self.listener.close()
        for t in self.threads:
            t.join(5)
