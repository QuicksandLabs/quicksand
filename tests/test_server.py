import concurrent.futures
import difflib
import hashlib
import json
import os
import select
import subprocess
import time

from support import CompilerCase, QS


SOURCE = """double_it(int n) {
    return n * 2
}

answer = double_it(5)
print("🌱", answer)
"""


def changes(old, new, name="main.q"):
    return "".join(difflib.unified_diff(
        old.splitlines(keepends=True), new.splitlines(keepends=True), "a/" + name, "b/" + name
    ))


def envelope(method, number=None, **params):
    request = {"jsonrpc": "2.0", "method": method, "params": params}
    if number is not None:
        request["id"] = number
    return request


def packet(request):
    body = json.dumps(request, ensure_ascii=False).encode()
    return f"Content-Length: {len(body)}\r\n\r\n".encode() + body


class SessionCase(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(SOURCE)
        self.uri = self.path.as_uri()
        self.sequence = 0

    def spawn(self, *args):
        env = dict(os.environ, XDG_CACHE_HOME=str(self.work / "cache"), XDG_STATE_HOME=str(self.work / "state"))
        self.process = subprocess.Popen(
            [QS, *args], cwd=self.work, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, bufsize=0
        )
        self.addCleanup(self.close_process, self.process)
        return self.process

    def close_process(self, process):
        if process.poll() is None:
            process.terminate()
        if process.stdin.closed:
            process.stdin = None
        try:
            _, errors = process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
            self.fail("server did not stop")
        self.assertNotIn(b"Sanitizer", errors)
        self.assertNotIn(b"runtime error:", errors)

    def receive(self, stream=None):
        if stream is None:
            stream = self.process.stdout
        ready, _, _ = select.select([stream], [], [], 5)
        self.assertTrue(ready, "server did not respond")
        result = stream.readline()
        self.assertTrue(result, "server stopped unexpectedly")
        return result

    def send(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def read_json(self):
        return json.loads(self.receive())

    def request(self, method, **params):
        self.sequence += 1
        self.send(json.dumps(envelope(method, self.sequence, **params)).encode() + b"\n")
        message = self.read_json()
        self.assertEqual(message["id"], self.sequence, message)
        return message

    def call(self, method, **params):
        message = self.request(method, **params)
        self.assertIn("result", message)
        return message["result"]

    def stop(self):
        self.assertIsNone(self.call("shutdown"))
        self.assertEqual(self.process.wait(timeout=5), 0)


class ServerTests(SessionCase):
    def test_numa_setting_is_part_of_native_identity(self):
        self.source("print([2, 4, 6])")
        self.spawn("serve")
        hashes = []
        for numa in (False, True, False):
            result = self.call("build", numa=numa)
            self.assertTrue(result["valid"])
            self.command("build", "--no-cache", *(["--numa"] if numa else []))
            hashes.append(result["hash"])
            self.assertEqual(result["hash"], hashlib.sha256((self.work / "main").read_bytes()).hexdigest())
        self.assertNotEqual(hashes[0], hashes[1])
        self.assertEqual(hashes[0], hashes[2])
        self.stop()

    def test_json_lines_analyze_and_build(self):
        self.spawn("serve")
        self.assertEqual(self.call("ping"), "pong")
        self.assertEqual(self.call("status")["pid"], self.process.pid)
        first = self.call("check")
        self.assertTrue(first["valid"], first)
        self.assertEqual(first["diagnostics"], [])
        self.assertGreater(first["instances"], 0)
        second = self.call("check")
        self.assertGreater(second["reused"]["syntax"], 0)
        self.assertGreater(second["reused"]["checks"], 0)
        result = self.call("build")
        self.assertTrue(result["valid"])
        binary = self.work / "main"
        self.assertFalse(binary.exists())
        self.command("build", "--no-cache")
        self.assertEqual(result["bytes"], binary.stat().st_size)
        self.assertEqual(result["hash"], hashlib.sha256(binary.read_bytes()).hexdigest())
        self.stop()

    def test_open_proofs_are_indexed_but_block_builds(self):
        self.spawn("serve", "--json", "-j2")
        sql = "select function,lemma,pending,tactic from proofs order by line"
        program = """lemma active(int n) ensures n==n { hole }
live(int n) { assert n==n by active(n); return n }
print(live(42))
"""
        self.source(program)
        rows = self.call("query", sql=sql)
        self.assertEqual(rows, [
            {"function": "active", "lemma": True, "pending": True, "tactic": "hole"},
            {"function": "live", "lemma": False, "pending": True, "tactic": "active"},
        ])
        self.assertFalse(self.call("check")["valid"])
        self.assertFalse(self.call("build")["valid"])
        self.source(program.replace("hole", "by omega"))
        self.assertTrue(self.call("build")["valid"])
        self.assertEqual([r["pending"] for r in self.call("query", sql=sql)], [False, False])
        self.source(program)
        self.assertFalse(self.call("build")["valid"])
        self.assertEqual(self.call("query", sql=sql), rows)
        self.stop()

    def test_sql_matches_cli_and_parametrized_queries(self):
        self.spawn("serve", "--json", "-j2")
        sql = "select caller, callee, line from calls where callee = $1"
        rows = self.call("query", sql=sql, args=["double_it"])
        self.assertEqual(rows, [{"caller": "main", "callee": "double_it", "line": 5}])
        self.assertEqual(rows, json.loads(self.command("query", "--format", "json", sql, "double_it").stdout))
        self.assertEqual(self.call("quicksand/query", sql=sql, args=["x' OR true"]), [])
        invalid = self.request("query", sql="delete from functions")
        self.assertEqual(invalid["error"]["code"], -32602)
        external = self.request("query", sql="select name from functions as of 'HEAD'")
        self.assertEqual(external["error"]["code"], -32602)
        self.assertIn("qs query", external["error"]["message"])
        self.assertEqual(self.call("ping"), "pong")

    def test_broken_source_recovers_and_reports_diagnostics(self):
        self.spawn("serve")
        self.assertTrue(self.call("check")["valid"])
        self.source("print(absent_value)\n")
        report = self.call("check")
        self.assertFalse(report["valid"])
        error = report["diagnostics"][0]
        self.assertEqual((error["kind"], error["file"], error["line"], error["column"]),
                         ("error", "main.q", 1, 7))
        self.assertIn("absent_value", error["message"])
        rows = self.call("query", sql="select message from diagnostics")
        self.assertEqual(rows, [{"message": error["message"]}])
        self.source(SOURCE)
        self.assertTrue(self.call("check")["valid"])

    def test_proposed_patches_are_isolated(self):
        self.spawn("serve")
        self.assertTrue(self.call("check")["valid"])
        broken = "print(unknown_variable)\n"
        variants = [
            {"text": broken}, {"patch": changes(SOURCE, broken)}, {"files": {"main.q": broken}},
            {"text": SOURCE}, {"patch": changes(SOURCE, "print(42)\n")}
        ]
        for index, variant in enumerate(variants):
            self.send(json.dumps(envelope("check", index, **variant)).encode() + b"\n")
        for index in range(len(variants)):
            response = self.read_json()
            self.assertEqual(response["id"], index)
            self.assertEqual(response["result"]["valid"], index >= 3)
        self.assertEqual(self.path.read_text(), SOURCE)
        self.assertEqual(self.call("status")["documents"], 0)
        self.assertTrue(self.call("check")["valid"])

    def test_scope_is_enforced_for_sources_and_outputs(self):
        root = self.work / "sandbox"
        root.mkdir()
        (root / "main.q").write_text("print(5)\n")
        (root / "outside.q").symlink_to(self.path)
        self.spawn("serve", "--root", "sandbox")
        self.assertTrue(self.call("check")["valid"])
        for options in [
            {"file": "../main.q"}, {"file": str(self.path)}, {"file": "outside.q"},
            {"file": "artifact.bin"}, {"files": {"outside.q": SOURCE}},
            {"output": "main"}, {"run": True}, {"noCache": "true"}, {"numa": "true"}, {"target": "v8"}, {"cpu": "unknown"},
            {"file": 123}, {"out": "unsafe"}, {"unexpected": False}
        ]:
            with self.subTest(options=options):
                self.assertEqual(self.request("build", **options)["error"]["code"], -32602)
        self.assertFalse((root / "main").exists())
        self.assertEqual(self.request("run")["error"]["code"], -32601)
        self.assertEqual(self.path.read_text(), SOURCE)

    def test_json_parse_errors_are_isolated(self):
        self.spawn("serve", "--json")
        for raw in [
            b"{", b'{"id":1,"id":2}', b'{"method":"ping","bad":"\xff"}',
            b'{"op":"\\ud800"}', b'{"op":"\\udc00"}', b'{"op":"\\u0000"}',
            b'{"id":123456789012345678912345}', b'{"id":01}', b'{"op":1e+}',
            b"[" * 100 + b"]" * 100, b"\x00"
        ]:
            self.send(raw + b"\n")
            self.assertEqual(self.read_json()["error"]["code"], -32700, raw)
        self.send(b'{"op":"ping","id":"\\ud83c\\udf31"}\n')
        self.assertEqual(self.read_json()["id"], "🌱")
        self.assertEqual(self.call("ping"), "pong")

    def test_workspace_directory_is_pinned_while_serving(self):
        sandbox = self.work / "sandbox"
        sandbox.mkdir()
        (sandbox / "main.q").write_text(SOURCE)
        self.spawn("serve", "--root", "sandbox")
        self.assertTrue(self.call("check")["valid"])
        sandbox.rename(self.work / "original")
        sandbox.mkdir()
        (sandbox / "main.q").write_text("print(missing)\n")
        self.assertEqual(self.request("check", noCache=True)["error"]["code"], -32602)

    def test_json_fragmentation_and_eof(self):
        self.spawn("serve", "--json")
        for part in [b'{"i', b'd":10,"op":"ping"}\n{"op":"sta', b'tus","id":11}']:
            self.send(part)
        self.process.stdin.close()
        self.assertEqual(self.read_json()["result"], "pong")
        self.assertEqual(self.read_json()["id"], 11)
        self.assertEqual(self.process.wait(timeout=5), 0)


class EditorCase(SessionCase):
    def read_lsp(self):
        header = self.receive()
        self.assertTrue(header.startswith(b"Content-Length: "), header)
        size = int(header.split(b":", 1)[1])
        self.assertEqual(self.receive(), b"\r\n")
        body = bytearray()
        while len(body) != size:
            self.assertTrue(select.select([self.process.stdout], [], [], 5)[0])
            chunk = self.process.stdout.read(size - len(body))
            self.assertTrue(chunk)
            body.extend(chunk)
        return json.loads(body)

    def rpc(self, method, **params):
        self.sequence += 1
        self.send(packet(envelope(method, self.sequence, **params)))
        response = self.read_lsp()
        self.assertEqual(response["id"], self.sequence, response)
        return response

    def lsp(self, method, **params):
        response = self.rpc(method, **params)
        self.assertIn("result", response)
        return response["result"]

    def initialize(self):
        self.spawn("serve", "--lsp")
        result = self.lsp("initialize", rootUri=self.work.as_uri())
        self.assertEqual(result["capabilities"]["positionEncoding"], "utf-16")
        self.send(packet(envelope("initialized")))

    def update(self, method, version=None, source=None, **params):
        document = {"uri": self.uri}
        if version is not None:
            document["version"] = version
        if source is not None:
            document["text"] = source
        self.send(packet(envelope("textDocument/" + method, textDocument=document, **params)))

    def diagnostics(self):
        response = self.read_lsp()
        self.assertEqual(response["method"], "textDocument/publishDiagnostics")
        self.assertEqual(response["params"]["uri"], self.uri)
        return response["params"]["diagnostics"]

    def document(self, method, line=None, character=None, **params):
        if line is not None:
            params["position"] = {"line": line, "character": character}
        return self.lsp("textDocument/" + method, textDocument={"uri": self.uri}, **params)


class EditorTests(EditorCase):
    def test_lsp_handshake_and_shutdown(self):
        self.spawn("serve")
        message = packet(envelope("ping", 1)).replace(
            b"Content-Length:", b"Content-Type: application/vscode-jsonrpc; charset=utf-8\r\ncontent-length:"
        )
        for c in message:
            self.send(bytes([c]))
        self.assertEqual(self.read_lsp()["error"]["code"], -32002)
        self.assertEqual(self.rpc("initialize", rootUri="file:///")["error"]["code"], -32602)
        self.lsp("initialize")
        self.assertEqual(self.rpc("initialize")["error"]["code"], -32600)
        self.assertEqual(self.rpc("workspace/unknown")["error"]["code"], -32601)
        self.assertIsNone(self.lsp("shutdown"))
        self.assertEqual(self.rpc("ping")["error"]["code"], -32600)
        self.send(packet(envelope("exit")))
        self.assertEqual(self.process.wait(timeout=5), 0)

    def test_document_queries_resolve_symbols_and_unicode(self):
        self.initialize()
        self.update("didOpen", 1, SOURCE)
        self.assertEqual(self.diagnostics(), [])
        symbols = self.document("documentSymbol")
        self.assertEqual([s["name"] for s in symbols], ["double_it"])
        self.assertEqual(symbols[0]["selectionRange"]["end"]["character"], 9)
        self.assertEqual(symbols[0]["range"]["end"]["line"], 2)
        hover = self.document("hover", 5, 13)
        self.assertEqual(hover["contents"]["value"], "answer int")
        self.assertEqual(hover["range"]["start"], {"line": 5, "character": 12})
        definition = self.document("definition", 5, 13)
        self.assertEqual(definition["uri"], self.uri)
        self.assertEqual(definition["range"]["start"], {"line": 4, "character": 0})
        self.assertEqual(self.document("definition", 4, 12)["range"], symbols[0]["selectionRange"])
        refs = self.document("references", 0, 1, context={"includeDeclaration": True})
        self.assertEqual([x["range"]["start"]["line"] for x in refs], [0, 4])
        uses = self.document("references", 4, 0, context={"includeDeclaration": False})
        self.assertEqual([x["range"]["start"]["line"] for x in uses], [5])
        self.assertIsNone(self.document("hover", 3, 0))

    def test_unsaved_stages_reuse_and_drop_without_writing(self):
        self.initialize()
        self.update("didOpen", 1, SOURCE.replace("5", "6"))
        self.assertEqual(self.diagnostics(), [])
        self.assertGreater(self.lsp("status")["cache"]["snapshots"], 0)
        reused = self.lsp("quicksand/check")["reused"]
        self.assertGreater(reused["syntax"], 0)
        self.assertGreater(reused["checks"], 0)
        self.assertEqual(self.lsp("quicksand/check", noCache=True)["reused"], {"syntax": 0, "checks": 0})
        self.assertEqual(self.lsp("status")["cache"]["snapshots"], 1)
        self.assertEqual(list((self.work / "cache" / "quicksand").glob("qs-*.bin")), [])
        if self.lsp("status")["cache"]["mode"] == "unix":
            self.command("cache", "clean")
            self.assertEqual(self.lsp("status")["cache"]["snapshots"], 0)
            self.assertEqual(self.lsp("quicksand/check")["reused"], {"syntax": 0, "checks": 0})
        self.update("didClose")
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.lsp("status")["cache"]["snapshots"], 0)
        self.assertEqual(self.path.read_text(), SOURCE)

    def test_cli_patch_uses_only_authenticated_same_workspace_overlay(self):
        self.initialize()
        proposed = SOURCE.replace("double_it", "triple").replace("n * 2", "n * 3")
        self.update("didOpen", 1, proposed)
        self.assertEqual(self.diagnostics(), [])
        patch = changes(proposed, "print(9)\n").encode()
        if self.lsp("status")["cache"]["mode"] == "unix":
            self.command("check", "--patch", stdin=patch)
        else:
            self.command("check", "--patch", stdin=patch, status=1)
        self.command("check", "--no-cache", "--patch", stdin=patch, status=1)
        self.assertEqual(self.document("documentSymbol")[0]["name"], "triple")
        self.assertEqual(self.path.read_text(), SOURCE)
        self.update("didClose")
        self.assertEqual(self.diagnostics(), [])
        self.command("check", "--patch", stdin=patch, status=1)

    def test_virtual_unsaved_entry_and_partial_edit(self):
        self.uri = (self.work / "new source.q").as_uri()
        self.initialize()
        self.update("didOpen", 1, SOURCE)
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.document("documentSymbol")[0]["name"], "double_it")
        self.update("didChange", 2, contentChanges=[{"text": SOURCE.replace("n * 2", "n + 2")}])
        self.assertEqual(self.diagnostics(), [])
        self.assertFalse((self.work / "new source.q").exists())
        self.assertEqual(self.document("definition", 4, 11)["uri"], self.uri)

    def test_open_documents_and_incremental_edits_in_utf16(self):
        self.initialize()
        text = 'print("🌱", broken)\n'
        self.update("didOpen", 1, text)
        errors = self.diagnostics()
        self.assertEqual(len(errors), 1)
        self.assertEqual(errors[0]["severity"], 1)
        self.assertEqual(errors[0]["range"]["start"], {"line": 0, "character": 12})
        self.assertEqual(self.document("diagnostic")["items"], errors)
        span = {"start": {"line": 0, "character": 12}, "end": {"line": 0, "character": 18}}
        self.update("didChange", 2, contentChanges=[{"range": span, "text": "9"}])
        self.assertEqual(self.diagnostics(), [])
        self.assertTrue(self.lsp("quicksand/check")["valid"])
        self.update("didChange", 1, contentChanges=[{"text": "broken"}])
        mid = {"line": 0, "character": 8}
        self.update("didChange", 3, contentChanges=[{"range": {"start": mid, "end": mid}, "text": "?"}])
        self.assertEqual(self.document("diagnostic")["items"], [])
        self.update("didChange", 3, contentChanges=[{"text": text}, {"range": span, "text": "11"}])
        self.assertEqual(self.diagnostics(), [])
        self.update("didSave", text=SOURCE)
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.lsp("status")["documents"], 1)
        self.update("didClose")
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.lsp("status")["documents"], 0)
        self.assertEqual(self.path.read_text(), SOURCE)

    def test_overlay_and_definition_across_files(self):
        lib = self.work / "lib file.q"
        lib.write_text("twice(int n) { return n + n }\n")
        self.source('#from "lib file.q" import twice\nprint(twice(5))\n')
        self.initialize()
        definition = self.document("definition", 1, 7)
        self.assertEqual(definition["uri"], lib.as_uri())
        self.assertEqual(definition["range"]["start"], {"line": 0, "character": 0})
        self.uri = lib.as_uri()
        self.update("didOpen", 1, "twice(int n) { return missing }\n")
        self.diagnostics()
        self.assertFalse(self.lsp("quicksand/check")["valid"])
        self.assertTrue(self.lsp("quicksand/check", files={lib.name: lib.read_text()})["valid"])
        self.assertFalse(self.lsp("quicksand/check")["valid"])
        self.update("didClose")
        self.assertEqual(self.diagnostics(), [])
        self.assertTrue(self.lsp("quicksand/check")["valid"])

    def test_stale_work_and_explicit_cancellation(self):
        self.initialize()
        token = 'cancel\n"🌱'
        query = envelope("quicksand/query", token, sql="select name from functions")
        self.send(packet(query) + packet(envelope("$/cancelRequest", id=token)))
        reply = self.read_lsp()
        self.assertEqual(reply["id"], token)
        self.assertEqual(reply["error"]["code"], -32800)
        first = envelope("textDocument/didOpen", textDocument={"uri": self.uri, "version": 1, "text": "oops"})
        second = envelope("textDocument/didChange", textDocument={"uri": self.uri, "version": 2},
                          contentChanges=[{"text": SOURCE}])
        self.send(packet(first) + packet(second))
        self.assertEqual(self.diagnostics(), [])
        self.assertTrue(self.lsp("quicksand/check")["valid"])

    def test_malformed_lsp_frames_fail_closed(self):
        for stream in [
            b"Content-Length: 1\r\nContent-Length: 2\r\n\r\n{}",
            b"Content-Length: +2\r\n\r\n{}",
            b"Content-Length: 42428888\r\n\r\n",
            b"Content-Length: 10\r\n\r\n{}",
            b"Content-Length: 2\n\n{}",
            b"Content-Type: text/plain\r\n\r\n{}",
            b"X-Long: " + b"v" * 8192 + b"\r\n\r\n"
        ]:
            with self.subTest(header=stream[:60]):
                response = self.command("serve", "--lsp", stdin=stream, status=1)
                self.assertIn(b"server stream", response.stderr)
                self.assertEqual(response.stdout, b"")


class CacheServerTests(SessionCase):
    def setUp(self):
        super().setUp()
        self.spawn("serve", "--json")
        self.mode = self.stats()["mode"]

    def stats(self):
        return self.call("status")["cache"]

    def test_automatic_clients_reuse_in_memory_and_clean_invalidate(self):
        self.assertIn(self.mode, {"unix", "disk"})
        for args in [
            ("check",), ("build",), ("query", "--format=json", "select count(*) from functions"), ("test",)
        ]:
            with self.subTest(args=args):
                before = self.stats()
                cold = self.command(*args)
                warm = self.command(*args)
                self.assertEqual((cold.stdout, cold.stderr), (warm.stdout, warm.stderr))
                after = self.stats()
                if self.mode == "unix":
                    self.assertGreater(after["hits"], before["hits"], args)
                    self.assertGreater(after["entries"], 0)
                    self.assertGreater(after["bytes"], 0)
        self.command("cache", "clean")
        cleared = self.stats()
        self.assertEqual(cleared["bytes"], 0)
        self.assertEqual(cleared["entries"], 0)
        self.assertTrue(self.call("check")["valid"])

    def test_uncached_clients_and_concurrent_builds(self):
        self.command("build")
        before = self.stats()
        self.command("check", "--no-cache")
        self.command("build", "--no-cache", "-o", "clean")
        self.assertTrue(self.call("check", noCache=True)["valid"])
        self.assertEqual(before, self.stats())
        expected = (self.work / "clean").read_bytes()

        def compile_one(index):
            name = f"copy-{index}"
            self.command("build", "-o", name, "-j", str(index % 4 + 1))
            return (self.work / name).read_bytes()

        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            for result in pool.map(compile_one, range(12)):
                self.assertEqual(result, expected)
        if self.mode == "unix":
            self.assertGreater(self.stats()["hits"], before["hits"])

    def test_external_cache_mutations_never_change_program(self):
        self.command("build")
        expected = (self.work / "main").read_bytes()
        entries = list((self.work / "cache" / "quicksand").glob("qs-*.bin"))
        self.assertTrue(entries)
        for file in entries:
            damaged = bytearray(file.read_bytes())
            damaged[-1] ^= 1
            file.write_bytes(damaged)
        self.command("build", "-o", "again")
        self.assertEqual((self.work / "again").read_bytes(), expected)
        self.source("print(789)\n")
        self.command("build")
        self.command("build", "--no-cache", "-o", "clean")
        self.assertEqual((self.work / "clean").read_bytes(), (self.work / "main").read_bytes())
        self.assertNotEqual((self.work / "main").read_bytes(), expected)

    def test_duplicate_daemon_is_rejected(self):
        result = self.command("serve", "--daemon", status=1)
        self.assertIn(b"cannot start compiler server", result.stderr)

    def test_server_survives_invalid_options_and_wrong_types(self):
        for options in [("--json", "--lsp"), ("--root", "none"), ("--file",), ("--run",), ("-j", "0"),
                        ("-j3", "-j", "4")]:
            self.command("serve", *options, status=1)
        for method, params in [
            ("query", {"args": 1}), ("query", {"sql": "select 1", "args": [False]}),
            ("check", {"text": 2}), ("check", {"files": None}), ("check", {"patch": 4}),
            ("check", {"files": [False]}), ("check", {"text": SOURCE, "patch": ""}),
        ]:
            self.assertIn("error", self.request(method, **params))
        self.assertEqual(self.call("ping"), "pong")


class ProposedPatchTests(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(SOURCE)

    def check(self, data, status=0):
        return self.command("check", "--patch", stdin=data.encode() if isinstance(data, str) else data, status=status)

    def test_git_diff_checks_without_writes(self):
        broken = changes(SOURCE, SOURCE.replace("answer = double_it(5)", "answer = missing(5)"))
        report = self.check("diff --git a/main.q b/main.q\nindex 152..233 100644\n" + broken, status=1)
        self.assertIn(b"missing", report.stderr)
        replacement = changes(SOURCE, SOURCE.replace("double_it", "twice"))
        self.check(replacement)
        self.assertEqual(self.path.read_text(), SOURCE)
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_check_patch_does_not_consume_or_modify_ordinary_result(self):
        self.command("check")
        entries = {f: f.read_bytes() for f in (self.work / "cache" / "quicksand").glob("qs-*.bin")}
        self.assertTrue(entries)
        self.check(json.dumps({"main.q": "print(missing)\n"}), status=1)
        self.check(json.dumps({"files": [{"path": "main.q", "text": "print(4)\n"}]}))
        self.assertEqual(entries, {f: f.read_bytes() for f in (self.work / "cache" / "quicksand").glob("qs-*.bin")})
        self.command("check")
        self.assertEqual(self.path.read_text(), SOURCE)

    def test_created_virtual_import_and_deleted_dependency(self):
        use = '#from "dep.q" import value\nprint(value(7))\n'
        dep = "value(int n) { return n + 1 }\n"
        creation = "--- /dev/null\n+++ b/dep.q\n@@ -0,0 +1 @@\n+" + dep
        self.check(changes(SOURCE, use) + creation)
        self.assertFalse((self.work / "dep.q").exists())
        self.source(use)
        (self.work / "dep.q").write_text(dep)
        deletion = "--- a/dep.q\n+++ /dev/null\n@@ -1 +0,0 @@\n-" + dep
        self.assertIn(b"removed", self.check(deletion, status=1).stderr)
        self.check(deletion + changes(use, SOURCE))
        self.assertEqual((self.work / "dep.q").read_text(), dep)

    def test_missing_final_newline_and_patch_file(self):
        self.source("print(1)")
        path = self.work / "change.diff"
        marker = "\\ No newline at end of file\n"
        path.write_text("--- a/main.q\n+++ b/main.q\n@@ -1 +1 @@\n-print(1)\n" + marker + "+print(2)\n" + marker)
        self.command("check", "--patch=change.diff")
        self.command("check", "main.q", "--patch", "change.diff")
        self.command("check", "--patch", "change.diff", "main.q")
        self.command("check", "--patch", "-", stdin=path.read_bytes())
        self.assertEqual(self.path.read_text(), "print(1)")

    def test_patch_rejects_path_escapes_and_inconsistent_hunks(self):
        for data in [
            "", "bad", "diff --git a b\n", '{"files":{"../outside.q":"print(1)"}}',
            '{"files":{"main.q":1}}', '{"files":{"note.txt":"print(1)"}}', b"\x00",
            changes("print(4)\n", SOURCE), "--- a/main.q\n+++ b/main.q\n@@ -1,9 +1,6 @@\n",
            "--- a/main.q\n+++ b/main.q\n@@ -0 +1 @@\n+aaa\n", "--- a/main.q\n+++ b/test.q\n",
            "--- a/main.q\n+++ b/main.q\n@@ -1 +2 @@\n-z\n+z\n",
            "--- /dev/null\n+++ b/main.q\n@@ -0,0 +1 @@\n+print(2)\n"
        ]:
            with self.subTest(patch=data):
                self.check(data, status=1)
                self.assertEqual(self.path.read_text(), SOURCE)
        self.assertEqual(list(self.work.iterdir()), [self.path])


class WatchTests(SessionCase):
    def wait_message(self, expected):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            line = self.receive(self.process.stderr)
            self.assertNotIn(b"Sanitizer", line)
            self.assertNotIn(b"runtime error:", line)
            if expected in line:
                return
        self.fail(f"expected watch output containing {expected!r}")

    def clean_image(self):
        self.command("build", "--no-cache", "-o", "clean")
        self.assertEqual((self.work / "watched").read_bytes(), (self.work / "clean").read_bytes())

    def test_watch_imports_rename_and_recovery(self):
        self.source('#from "dep.q" import add\nprint(add(4))\n')
        self.spawn("watch", "-o", "watched")
        self.wait_message(b"watching for source changes")
        dependency = self.work / "dep.q"
        dependency.write_text("add(int n) { return n + 1 }\n")
        self.wait_message(b"unverified")
        self.clean_image()
        before = (self.work / "watched").read_bytes()
        replacement = self.work / "temporary"
        replacement.write_text("add(int n) { return n + 2 }\n")
        replacement.replace(dependency)
        self.wait_message(b"unverified")
        self.clean_image()
        self.assertNotEqual((self.work / "watched").read_bytes(), before)
        before = (self.work / "watched").read_bytes()
        self.source("print(missing_value)\n")
        self.wait_message(b"missing_value")
        self.assertEqual((self.work / "watched").read_bytes(), before)
        self.source("print(7)\n")
        self.wait_message(b"unverified")
        self.clean_image()
        self.process.terminate()
        self.assertEqual(self.process.wait(timeout=5), 0)

    def test_invalid_watch_options_terminate(self):
        error = self.command("watch", "--interleave", status=1)
        self.assertIn(b"unsupported", error.stderr)
