"""Builds the hosted daemons of the old releases and runs them, natively or in containers of their real Dockerfile.

An old release has no way to be pointed at a stand-in, so its copy is built with one changed place: the one function
that writes an address (daemon_http.h) sends every request to $VNMOVE_PROVIDER. Nothing else of it is touched. The
release under test needs no change: it has NIMBUSD_TEST_PROVIDER (daemon_http.h), which works only with the test
clock's flag, a web token and the loopback bind.
"""

from __future__ import annotations

import atexit
import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path

import faults

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
TOKEN = "move-web-token"
# The releases the running instances were started on, oldest first, each with the driver headers its Dockerfile pins.
OLD = ("b6f9802", "v4.5.13", "v5.2.1")
NEW = "new"  # the release under test
BROKEN = "broken"  # the same with the faults of faults.py in it, all of them asleep
CONTEXT = ("lib", "include", "nimbusd", "test", "src/agent")
FAKE_KEYS = {
    "ANTHROPIC_API_KEY": "sk-ant-move-made-up-0000000000000000",
    "MISTRAL_API_KEY": "move-made-up-1111111111111111",
    "OPENAI_API_KEY": "sk-move-made-up-4444444444444444",
    "CUMULO_API_KEY": "ck-move-made-up-5555555555555555",
}


# ---- building -------------------------------------------------------------------------------------------------
def point_at_stand_in(source: str) -> str:
    """The one changed place of an old release: its address goes to $VNMOVE_PROVIDER/<host><path>."""
    head = 'std::string(req.tls ? "https://" : "http://") + req.host +'
    port = "(req.port && req.port != (req.tls ? 443 : 80)"
    if source.count(head) != 1 or source.count(port) != 1:
        raise ValueError("daemon_http.h does not have the one place that writes an address")
    out = source.replace(head, 'std::string(std::getenv("VNMOVE_PROVIDER")) + "/" + req.host +')
    out = out.replace(port, "(false && req.port != (req.tls ? 443 : 80)")
    return out if "#include <cstdlib>" in out else "#include <cstdlib>\n" + out


def pinned(dockerfile: str, arg: str) -> str:
    m = re.search(rf"^ARG {arg}=(\S+)$", dockerfile, re.M)
    if not m:
        raise ValueError(f"the Dockerfile pins no {arg}")
    return m.group(1)


def run(cmd: list[str], log: Path, **kw) -> None:
    with open(log, "ab") as f:
        if subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, check=False, **kw).returncode:
            raise SystemExit(f"failed: {' '.join(cmd[:4])} ... (see {log})")


def commit_tree(commit: str, root: Path) -> Path:
    """The sources of a commit that the daemon is built from."""
    shutil.rmtree(root.parent, ignore_errors=True)
    root.mkdir(parents=True)
    tar = subprocess.run(["git", "-C", str(REPO), "archive", commit, *CONTEXT], stdout=subprocess.PIPE, check=True)
    subprocess.run(["tar", "-x", "-C", str(root)], input=tar.stdout, check=True)
    return root


def broken_tree(root: Path) -> Path:
    """A copy of these sources as they are, with every fault in it; the last copy while they are the same."""
    listed = subprocess.run(["git", "-C", str(REPO), "ls-files", "-co", "--exclude-standard", "-z", *CONTEXT],
                            stdout=subprocess.PIPE, check=True).stdout.decode()  # fmt: skip
    names = [n for n in listed.split("\0") if n and (REPO / n).is_file()]
    seen = hashlib.sha256((repr(faults.FAULTS) + faults.TEST).encode())
    for name in names:
        seen.update(name.encode() + (REPO / name).read_bytes())
    ready = root / ".ready"
    if ready.exists() and ready.read_text() == seen.hexdigest():
        return root
    shutil.rmtree(root.parent, ignore_errors=True)
    for name in names:
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / name, root / name)
    faults.place_all(root)
    ready.write_text(seen.hexdigest())
    return root


def old_tree(version: str, work: Path) -> Path:
    """A copy of an old release's sources with the one changed place."""
    root = work / "src" / version / "nimbus"
    if version == BROKEN:
        return broken_tree(root)
    if (root / ".ready").exists():
        return root
    commit_tree(version, root)
    http = root / "nimbusd" / "src" / "daemon_http.h"
    http.write_text(point_at_stand_in(http.read_text(encoding="utf-8")), encoding="utf-8")
    (root / ".ready").write_text("")
    return root


def build_native(version: str, work: Path, drivers: Path, json_lib: Path) -> Path:
    """The old daemon as a program of this machine. `drivers`: a clone of solide-drivers, `json_lib`: ArduinoJson."""
    root = old_tree(version, work)
    exe = root / "nimbusd" / "build" / "nimbusd"
    if exe.exists():
        return exe
    ref = pinned((root / "nimbusd" / "Dockerfile").read_text(encoding="utf-8"), "SOLIDE_DRIVERS_REF")
    side = root.parent / "solide-drivers"
    side.mkdir(exist_ok=True)
    tar = subprocess.run(
        ["git", "-C", str(drivers), "archive", ref, "include", "src"], stdout=subprocess.PIPE, check=True
    )
    subprocess.run(["tar", "-x", "-C", str(side)], input=tar.stdout, check=True)
    libs = root / ".pio" / "libdeps" / "native"
    libs.mkdir(parents=True, exist_ok=True)
    shutil.copytree(json_lib, libs / "ArduinoJson", dirs_exist_ok=True)
    run(["make", "-C", str(root / "nimbusd"), f"-j{os.cpu_count() or 2}", "daemon"], work / f"build-{version}.log")
    return exe


def without_tests(dockerfile: str) -> str:
    """The build step without the tests, on every core: an old release's ran when it was released, this one's run in
    nimbusd-linux.yml and again where the image to publish is built."""
    text, n = re.subn(
        r"^RUN make clean && make( -j\S+)? daemon && make( -j\S+)? test$",
        'RUN make clean && make -j"$(nproc)" daemon',
        dockerfile,
        flags=re.M,
    )
    if n != 1:
        raise ValueError(f"the build step of the Dockerfile was found {n} times")
    return text


def build_image(version: str, work: Path) -> str:
    """The daemon's own Dockerfile, over the changed copy of an old release or over this commit as it is."""
    root = commit_tree("HEAD", work / "src" / version / "nimbus") if version == NEW else old_tree(version, work)
    dockerfile = root / "nimbusd" / "Dockerfile.vnmove"
    text = (root / "nimbusd" / "Dockerfile").read_text(encoding="utf-8")
    dockerfile.write_text(without_tests(text), encoding="utf-8")
    tag = f"vnmove:{version}"
    run(["docker", "build", "--platform", "linux/amd64", "-t", tag, "-f", str(dockerfile), str(root)],
        work / f"build-{version}.log")  # fmt: skip
    return tag


def save_image(version: str, work: Path) -> Path:
    """Builds one image and keeps it as a file, for a machine that does not build (load_image)."""
    out = work / "images" / f"{version}.tar"
    out.parent.mkdir(parents=True, exist_ok=True)
    docker("save", "-o", str(out), build_image(version, work))
    return out


def load_image(version: str, folder: Path) -> str:
    docker("load", "-i", str(folder / f"{version}.tar"))
    return f"vnmove:{version}"


def take_out(image: str, name: str, work: Path) -> Path:
    """The daemon of an image as a program of this machine (Linux only)."""
    out = work / "taken-out" / name / "nimbusd"
    out.parent.mkdir(parents=True, exist_ok=True)
    box = docker("create", "--platform", "linux/amd64", image)
    docker("cp", f"{box}:/usr/local/bin/nimbusd", str(out))
    docker("rm", box)
    return out


def build_shim(work: Path) -> Path:
    """The wall-clock shift of one process (clock_shift.c), so an old release can live through several days."""
    mac = sys.platform == "darwin"
    out = work / ("clock_shift.dylib" if mac else "clock_shift.so")
    if not out.exists():
        kind = ["-dynamiclib"] if mac else ["-shared", "-fPIC"]
        run(["cc", *kind, "-O1", "-o", str(out), str(HERE / "clock_shift.c")], work / "build-shim.log")
    return out


def docker(*args: str) -> str:
    r = subprocess.run(["docker", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if r.returncode:
        raise RuntimeError(f"docker {args[0]}: {r.stderr.decode(errors='replace')[:300]}")
    return r.stdout.decode(errors="replace").strip()


# ---- running --------------------------------------------------------------------------------------------------
def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Refused(RuntimeError):
    """The page's chat did not take a message."""


@dataclass
class Start:
    """What one start of a daemon gets. `held`: it will be killed on the way, so the caller sees it from its first moment."""

    data: Path
    port: int
    log: Path
    env: dict[str, str]
    shim: Path
    held: bool = False


class Daemon:
    """One running daemon over one data folder, spoken to as the web page speaks to it."""

    running: set[Daemon] = set()

    def __init__(self, s: Start) -> None:
        self.data, self.port, self.log = s.data, s.port, s.log
        self.peak_kb = 0
        self.log_from = self.log.stat().st_size if self.log.exists() else 0
        Daemon.running.add(self)

    def call(self, path: str, form: dict | None = None, seconds: float = 60.0) -> tuple[int, str]:
        """One call as the page makes it: while a turn runs the instance answers 503, and the page asks again."""
        end = time.monotonic() + seconds
        while True:
            answer = self._call(path, form)
            if answer[0] != 503 or time.monotonic() > end:
                return answer
            time.sleep(0.05)

    def _call(self, path: str, form: dict | None, timeout: float = 30.0) -> tuple[int, str]:
        body = urllib.parse.urlencode(form).encode() if form is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", data=body)
        req.add_header("X-Nimbus-Token", TOKEN)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:  # noqa: S310 - loopback only
                return r.status, r.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode("utf-8", "replace")

    def get(self, path: str):
        status, text = self.call(path)
        if status != 200:
            return None
        try:
            return json.loads(text)
        except ValueError:
            return text

    def wait_ready(self, seconds: float = 60.0) -> None:
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                if self._call("/api/state", None, timeout=2)[0] == 200:
                    return
            except OSError:
                pass
            if not self.alive():
                break
            time.sleep(0.05)
        raise RuntimeError(f"the daemon on {self.data} did not start (see {self.log})")

    def say(self, text: str, seconds: float = 60.0) -> str:
        """One message on the page; the answer once it is there."""
        status, body = self.call("/api/chat", {"text": text})
        if status != 200:
            raise Refused(f"{status} {body}")
        turn = json.loads(body)["turn"]
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            d = self.get(f"/api/chat?turn={turn}") or {}
            if d.get("reply") or not d.get("pending", True):
                return d.get("reply", "")
            time.sleep(0.03)
        raise RuntimeError(f"no answer to {text[:40]!r}")

    def alive(self) -> bool:
        raise NotImplementedError

    def log_text(self) -> str:
        """What this start wrote."""
        return self.log.read_bytes()[self.log_from :].decode("utf-8", "replace") if self.log.exists() else ""


@atexit.register
def end_all() -> None:
    """No daemon outlives the tool, however it ends."""
    for d in list(Daemon.running):
        d.kill()


class NativeDaemon(Daemon):
    def __init__(self, exe: Path, s: Start) -> None:
        super().__init__(s)
        self.code: int | None = None
        env = dict(s.env, PATH="/usr/bin:/bin", NIMBUSD_DATA_DIR=str(s.data))
        if env.get("VNMOVE_SHIFT"):
            env["DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"] = str(s.shim)
        with open(s.log, "ab") as f:
            self.p = subprocess.Popen([str(exe)], env=env, stdout=f, stderr=subprocess.STDOUT)

    def alive(self) -> bool:
        return self.code is None and self._reap(os.WNOHANG) is None

    def _reap(self, flags: int) -> int | None:
        if self.code is not None:
            return self.code
        pid, status, usage = os.wait4(self.p.pid, flags)
        if not pid:
            return None
        self.code = self.p.returncode = os.waitstatus_to_exitcode(status)
        Daemon.running.discard(self)
        self.peak_kb = usage.ru_maxrss // (1024 if sys.platform == "darwin" else 1)
        return self.code

    def wait_end(self, seconds: float = 40.0) -> int | None:
        end = time.monotonic() + seconds
        while time.monotonic() < end and self._reap(os.WNOHANG) is None:
            time.sleep(0.02)
        return self.code

    def stop(self) -> int | None:
        if self.alive():
            self.p.send_signal(signal.SIGTERM)
        if self.wait_end() is None:
            self.kill()
            raise RuntimeError(f"the daemon did not stop by itself (see {self.log})")
        return self.code

    def kill(self) -> None:
        if self.alive():
            self.p.kill()
            self._reap(0)


class ContainerDaemon(Daemon):
    """The same in a container: the volume, the memory limit of a hosted instance, and the host's loopback."""

    count = 0
    HOLD = "while [ ! -e /hold/go ]; do sleep 0.01; done; exec /usr/local/bin/nimbusd"

    def __init__(self, image: str, s: Start) -> None:
        super().__init__(s)
        ContainerDaemon.count += 1
        self.name = f"vnmove-{os.getpid()}-{ContainerDaemon.count}"
        self.pid = 0
        cmd = ["run", "-d", "--name", self.name, "--platform", "linux/amd64", "--network", "host",
               "--user", f"{os.getuid()}:{os.getgid()}", "--memory", "256m", "--memory-swap", "256m",
               "-v", f"{s.data}:/data"]  # fmt: skip
        env = dict(s.env)
        if env.get("VNMOVE_SHIFT"):
            cmd += ["-v", f"{s.shim}:/clock_shift.so:ro"]
            env["LD_PRELOAD"] = "/clock_shift.so"
        for k, v in env.items():
            cmd += ["-e", f"{k}={v}"]
        if not s.held:
            docker(*cmd, image)
            return
        # docker needs longer to come back than the daemon to move in: it waits at the door until its number is known.
        hold = s.data.parent / f"{s.data.name}-hold"
        shutil.rmtree(hold, ignore_errors=True)
        hold.mkdir()
        docker(*cmd, "-v", f"{hold}:/hold:ro", "--entrypoint", "/bin/sh", image, "-c", self.HOLD)
        self.pid = int(docker("inspect", "-f", "{{.State.Pid}}", self.name))
        (hold / "go").write_text("")

    def alive(self) -> bool:
        return self in Daemon.running and docker("inspect", "-f", "{{.State.Running}}", self.name) == "true"

    def _output(self) -> bytes:
        r = subprocess.run(["docker", "logs", self.name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
        return r.stdout

    def log_text(self) -> str:
        return self._output().decode("utf-8", "replace") if self in Daemon.running else super().log_text()

    def _finish(self) -> int:
        code = int(docker("wait", self.name))  # the exit code, once docker has seen the end
        with open(self.log, "ab") as f:
            f.write(self._output())
        docker("rm", "-f", self.name)
        Daemon.running.discard(self)
        return code

    def read_peak(self) -> None:
        for path in ("/sys/fs/cgroup/memory.peak", "/sys/fs/cgroup/memory/memory.max_usage_in_bytes"):
            r = subprocess.run(["docker", "exec", self.name, "cat", path], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, check=False)  # fmt: skip
            if r.returncode == 0 and r.stdout.strip().isdigit():
                self.peak_kb = int(r.stdout) // 1024
                return
        raise RuntimeError("the container's memory peak cannot be read")

    def stop(self) -> int:
        self.read_peak()
        docker("stop", "-t", "40", self.name)
        return self._finish()

    def kill(self) -> None:
        if self.pid:
            os.kill(self.pid, signal.SIGKILL)
            self.pid = 0
        elif self.alive():
            docker("kill", self.name)
        if self in Daemon.running:
            self._finish()
