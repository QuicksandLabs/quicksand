import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

INCLUDE = re.compile(rb'^\s*#\s*include\s+("[^"\n]+"|<[^>\n]+>)', re.MULTILINE)
DIRECTIVE = re.compile(rb'^\s*#\s*(include(?:_next)?)\b', re.MULTILINE)
TIMING = re.compile(r"^GOTO program (?:creation|processing) time: [0-9.]+s\s*$", re.MULTILINE)
VIRTUAL_HEADERS = {"assert.h", "stdbool.h", "stddef.h", "stdint.h"}
MODEL_FILE = re.compile(r"^\s*// \d+ file (.*?) line \d+", re.MULTILINE)
ENVIRONMENT = ("PATH", "LD_LIBRARY_PATH", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
               "LIBRARY_PATH", "LANG", "LC_ALL", "HOME")


def digest_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def digest_json(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def self_contained_tool(path):
    with path.open("rb") as stream:
        header = stream.read(64)
        if len(header) != 64 or header[:6] != b"\x7fELF\x02\x01":
            return False
        offset = struct.unpack_from("<Q", header, 32)[0]
        size, count = struct.unpack_from("<HH", header, 54)
        if size < 56 or not count or count == 65535:
            return False
        loaded = False
        for index in range(count):
            stream.seek(offset + index * size)
            raw = stream.read(4)
            if len(raw) != 4:
                return False
            kind = struct.unpack("<I", raw)[0]
            if kind in (2, 3):
                return False
            loaded |= kind == 1
        return loaded

def local_sources(root, command):
    includes = []
    for index, arg in enumerate(command):
        if arg == "-I":
            includes.append(root / command[index + 1])
        elif arg.startswith("-I") and len(arg) > 2:
            includes.append(root / arg[2:])
        elif arg.startswith(("--include", "--idirafter", "-include", "-isystem", "--nostdinc")):
            return None
    todo = [root / arg for arg in command[1:] if arg.endswith(".c")]
    if not todo:
        return None
    files = {}
    while todo:
        path = todo.pop().resolve()
        try:
            name = path.relative_to(root).as_posix()
        except ValueError:
            return None
        if name in files:
            continue
        contents = path.read_bytes()
        files[name] = hashlib.sha256(contents).hexdigest()
        unfolded = contents.replace(b"\\\r\n", b"").replace(b"\\\n", b"")
        directives = list(DIRECTIVE.finditer(unfolded))
        literals = list(INCLUDE.finditer(unfolded))
        if len(directives) != len(literals) or any(match[1] != b"include" for match in directives):
            return None
        for match in literals:
            token = match[1]
            quoted = token.startswith(b'"')
            filename = os.fsdecode(token[1:-1])
            if Path(filename).is_absolute():
                return None
            search = ([path.parent] if quoted else []) + includes
            dependency = next((base / filename for base in search if (base / filename).is_file()), None)
            if dependency is not None:
                todo.append(dependency)
            elif quoted or filename not in VIRTUAL_HEADERS:
                return None
    return files


class ProofCache:
    def __init__(self, root, directory):
        self.root = root.resolve()
        self.directory = directory.resolve()
        self.tool = None
        self.environment = {}
        self.fingerprint = None
        path = shutil.which("esbmc")
        if not path:
            return
        try:
            self.tool = Path(path).resolve()
            if not self_contained_tool(self.tool):
                return
            before = self.stat()
            self.environment = {k: v for k, v in os.environ.items()
                                if k in ENVIRONMENT or k.startswith(("ESBMC_", "LC_"))}
            self.fingerprint = digest_json({
                "tool": digest_file(self.tool),
                "runner": digest_file(self.root / "tests/verification/run.py"),
                "cache": digest_file(Path(__file__)),
                "environment": self.environment,
            })
            self.tool_stat = self.stat()
            if before != self.tool_stat:
                self.fingerprint = None
                return
            self.directory.mkdir(parents=True, exist_ok=True)
        except OSError:
            self.fingerprint = None

    def stat(self):
        st = self.tool.stat()
        return (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns)

    def key(self, command):
        if not self.fingerprint or command[0] != "esbmc":
            return None
        try:
            if self.stat() != self.tool_stat:
                return None
            sources = local_sources(self.root, command)
            if not sources:
                return None
            model = subprocess.run([str(self.tool), *command[1:], "--goto-functions-only"],
                                   cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   timeout=60, text=True)
            if model.returncode or "with esbmclibc" not in model.stdout or "END_FUNCTION" not in model.stdout:
                return None
            normalized = TIMING.sub("", model.stdout)
            for location in MODEL_FILE.findall(normalized):
                if location.startswith("/esbmc-vfs/") or location == "esbmc_intrinsics.h":
                    continue
                path = (self.root / location).resolve()
                try:
                    name = path.relative_to(self.root).as_posix()
                except ValueError:
                    return None
                if name not in sources:
                    if not path.is_file():
                        return None
                    sources[name] = digest_file(path)
            return digest_json({"fingerprint": self.fingerprint, "command": command,
                                "sources": sources, "model": normalized})
        except (OSError, subprocess.TimeoutExpired, ValueError):
            return None

    def read(self, key):
        if key is None:
            return None
        try:
            stored = json.loads((self.directory / (key + ".json")).read_text())
            if stored.get("key") == key and isinstance(stored.get("output"), str):
                return stored["output"]
        except (OSError, ValueError, AttributeError):
            pass
        return None

    def write(self, key, output):
        if key is None:
            return
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=self.directory,
                                             delete=False) as stream:
                temporary = Path(stream.name)
                json.dump({"key": key, "output": output}, stream)
            temporary.replace(self.directory / (key + ".json"))
        except OSError:
            pass
        finally:
            if temporary is not None:
                try:
                    temporary.unlink(missing_ok=True)
                except OSError:
                    pass
