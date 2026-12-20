from test_server import EditorCase, SOURCE, envelope, packet


MODEL = """struct Pair { int id }
read_value(input) { return input.id }
"""

ENTRY = """#from "model.q" import Pair, read_value
item = Pair(7)
print(read_value(item))
"""


class ProjectEditor(EditorCase):
    def model(self):
        self.source(ENTRY)
        model = self.work / "model.q"
        model.write_text(MODEL)
        self.initialize()
        self.uri = model.as_uri()
        self.update("didOpen", 1, MODEL)
        self.assertEqual(self.diagnostics(), [])
        return model

    def completions(self, line, column):
        result = self.document("completion", line, column)
        self.assertFalse(result["isIncomplete"], result)
        labels = [item["label"] for item in result["items"]]
        self.assertEqual(labels, sorted(set(labels)))
        return {item["label"]: item["detail"] for item in result["items"]}

    def test_contextual_hover_definition_and_project_references(self):
        model = self.model()
        hover = self.document("hover", 1, 28)
        self.assertEqual(hover["contents"]["value"], "input Pair")
        definition = self.document("definition", 1, 34)
        self.assertEqual(definition["uri"], model.as_uri())
        self.assertEqual(definition["range"]["start"], {"line": 0, "character": 18})
        references = self.document("references", 1, 2, context={"includeDeclaration": True})
        self.assertEqual([(x["uri"], x["range"]["start"]["line"]) for x in references],
                         [(model.as_uri(), 1), (self.path.as_uri(), 0), (self.path.as_uri(), 2)])
        self.assertEqual(self.completions(1, 33), {"id": "int"})
        self.assertEqual(self.completions(1, 26)["input"], "Pair")

    def test_unsaved_changes_update_dependent_editor_results(self):
        model = self.model()
        self.uri = self.path.as_uri()
        edited = ENTRY + "print(read_value(Pair(20)))\n"
        self.update("didOpen", 1, edited)
        self.assertEqual(self.diagnostics(), [])
        self.uri = model.as_uri()
        refs = self.document("references", 1, 3, context={"includeDeclaration": False})
        self.assertEqual([s["range"]["start"]["line"] for s in refs], [0, 2, 3])
        self.uri = self.path.as_uri()
        self.update("didClose")
        self.assertEqual(self.diagnostics(), [])
        self.uri = model.as_uri()
        refs = self.document("references", 1, 3, context={"includeDeclaration": False})
        self.assertEqual([s["range"]["start"]["line"] for s in refs], [0, 2])
        self.assertEqual(self.path.read_text(), ENTRY)
        self.assertEqual(model.read_text(), MODEL)

    def test_project_edit_cancels_pending_dependency_request(self):
        self.model()
        request = envelope("textDocument/references", 783, textDocument={"uri": self.uri},
                           position={"line": 1, "character": 0}, context={"includeDeclaration": False})
        self.uri = self.path.as_uri()
        edit = envelope("textDocument/didOpen", textDocument={"uri": self.uri, "version": 1, "text": ENTRY})
        self.send(packet(request) + packet(edit))
        reply = self.read_lsp()
        self.assertEqual(reply["id"], 783)
        self.assertEqual(reply["error"]["code"], -32801)
        self.assertEqual(self.diagnostics(), [])

    def test_custom_entry_defaults_to_its_own_import_graph(self):
        module = self.work / "data 🌱.q"
        module.write_text(MODEL)
        entry = self.work / "entry.q"
        entry.write_text(ENTRY.replace("model.q", module.name))
        self.spawn("serve", "--lsp", "--file", entry.name)
        capabilities = self.lsp("initialize", rootUri=self.work.as_uri())["capabilities"]
        self.assertEqual(capabilities["completionProvider"]["triggerCharacters"], ["."])
        self.assertTrue(capabilities["workspaceSymbolProvider"])
        self.assertTrue(capabilities["documentHighlightProvider"])
        self.uri = module.as_uri()
        refs = self.document("references", 1, 1, context={"includeDeclaration": False})
        self.assertEqual([r["uri"] for r in refs], [entry.as_uri(), entry.as_uri()])
        self.assertEqual(self.lsp("workspace/symbol", query="double_it"), [])
        self.assertEqual(self.lsp("workspace/symbol", query="PAIR")[0]["location"]["uri"], self.uri)

    def test_transitive_imports_use_entry_and_unsaved_sources(self):
        self.source('#from "middle.q" import outer\nprint(outer(7))')
        (self.work / "middle.q").write_text('#from "deep.q" import inner\nouter(x) { return inner(x) }')
        deep = self.work / "deep.q"
        self.initialize()
        self.uri = deep.as_uri()
        self.update("didOpen", 2, "inner(v) { return v }")
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.document("hover", 0, 18)["contents"]["value"], "v int")
        references = self.document("references", 0, 2, context={"includeDeclaration": True})
        self.assertEqual([r["uri"] for r in references],
                         [deep.as_uri(), (self.work / "middle.q").as_uri(), (self.work / "middle.q").as_uri()])
        self.assertFalse(deep.exists())

    def test_workspace_symbols_query_the_reachable_project(self):
        model = self.model()
        (self.work / "extra.q").write_text("read_unrelated() { return 100 }")
        symbols = self.lsp("workspace/symbol", query="ReAd")
        self.assertEqual([r["name"] for r in symbols], ["read_value"])
        self.assertEqual(symbols[0]["location"]["uri"], model.as_uri())
        self.assertEqual(symbols[0]["location"]["range"]["start"], {"line": 1, "character": 0})
        fields = self.lsp("workspace/symbol", query="id")
        self.assertEqual([(r["name"], r["containerName"], r["kind"]) for r in fields], [("id", "Pair", 8)])
        self.assertEqual([r["name"] for r in self.lsp("workspace/symbol", query="")], ["Pair", "id", "read_value"])
        self.assertEqual(self.rpc("workspace/symbol", query=0)["error"]["code"], -32602)

    def test_document_highlights_exclude_references_from_other_files(self):
        self.model()
        highlights = self.document("documentHighlight", 0, 18)
        self.assertEqual([h["range"]["start"]["line"] for h in highlights], [0, 1])
        self.assertTrue(all("uri" not in h for h in highlights))
        self.assertEqual(self.document("documentHighlight", 1, 2)[0]["range"]["start"]["line"], 1)
        self.assertEqual(self.document("documentHighlight", 1, 17), [])

    def test_variable_completion_tracks_scope_and_initializer(self):
        source = """calc(int n) {
    x = n + 1
    if n > 0 {
        y = n + 2
        print(x,y)
    }
    return x
}
print(calc(2))
"""
        self.source(source)
        self.initialize()
        self.assertEqual(self.completions(1, 8), {"n": "int", "calc": "function"})
        self.assertEqual(self.completions(4, 14), {"n": "int", "x": "int", "y": "int", "calc": "function"})
        self.assertEqual(self.completions(6, 11), {"n": "int", "x": "int", "calc": "function"})
        self.assertEqual(self.completions(8, 6), {"calc": "function"})

    def test_member_and_qualified_module_completion_respect_visibility(self):
        module = self.work / "objects.q"
        module.write_text("""class Thing {
    int visible
    private str secret
    size() { return secret.len() }
    private hidden() { return secret }
}
make() { return Thing(3,"text") }
private other() { return 1 }
""")
        self.source('#import "objects.q" as api\nvalue = api.make()\nprint(value.visible)')
        self.initialize()
        self.assertEqual(self.completions(1, 12), {"Thing": "class", "make": "function"})
        self.assertEqual(self.completions(2, 12), {"visible": "int", "size": "method"})

    def test_polymorphic_field_definitions_are_not_arbitrary(self):
        source = """struct Left { int id }
struct Right { str id }
read_id(value) { return value.id }
print(read_id(Left(1)), read_id(Right("a")))
"""
        self.source(source)
        self.initialize()
        definitions = self.document("definition", 2, 30)
        self.assertEqual(sorted(d["range"]["start"]["line"] for d in definitions), [0, 1])
        detail = self.document("hover", 2, 30)["contents"]["value"]
        self.assertIn("id int", detail)
        self.assertIn("id str", detail)
        refs = self.document("references", 2, 30, context={"includeDeclaration": True})
        self.assertEqual(sorted(r["range"]["start"]["line"] for r in refs), [0, 1, 2])
        result = self.document("completion", 2, 30)
        self.assertTrue(result["isIncomplete"])
        self.assertEqual(result["items"], [])

    def test_invalid_current_edit_does_not_offer_stale_symbols(self):
        self.initialize()
        self.update("didOpen", 1, SOURCE)
        self.assertEqual(self.diagnostics(), [])
        self.update("didChange", 2, contentChanges=[{"text": 'print(1)\nprint("unterminated)\n'}])
        diagnostics = self.diagnostics()
        self.assertEqual(len(diagnostics), 1)
        self.assertEqual(diagnostics[0]["range"]["start"], {"line": 1, "character": 6})
        self.assertEqual(self.document("completion", 1, 1), {"isIncomplete": True, "items": []})
        self.assertEqual(self.lsp("workspace/symbol", query=""), [])
        self.assertIsNone(self.document("definition", 0, 1))

    def test_detached_document_uses_its_own_compilation(self):
        self.initialize()
        detached = self.work / "detached.q"
        source = "other = 3\nprint(other)"
        self.uri = detached.as_uri()
        self.update("didOpen", 1, source)
        self.assertEqual(self.diagnostics(), [])
        self.assertEqual(self.document("hover", 1, 6)["contents"]["value"], "other int")
        self.assertEqual(self.completions(1, 6), {"other": "int"})
        self.assertFalse(detached.exists())
        self.assertEqual(self.path.read_text(), SOURCE)
