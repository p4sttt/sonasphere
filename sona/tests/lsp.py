"""Exercise the installed or build-tree language server over its public transport."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SERVER = Path(sys.argv.pop(1)).resolve()


def pos(line, char):
    return {"line": line, "character": char}


def size(text):
    return len(text.encode("utf-16-le")) // 2


class Conversation:
    def __init__(self):
        self.messages = []
        self.request("initialize", 0, {"capabilities": {}})
        self.notify("initialized", {})

    def notify(self, method, params):
        self.messages.append({"jsonrpc": "2.0", "method": method, "params": params})

    def request(self, method, request_id, params):
        self.notify(method, params)
        self.messages[-1]["id"] = request_id

    def open(self, uri, text):
        self.notify("textDocument/didOpen", {"textDocument": {
            "uri": uri, "languageId": "sona", "version": 1, "text": text}})

    def change(self, uri, version, *changes):
        self.notify("textDocument/didChange", {"textDocument": {
            "uri": uri, "version": version}, "contentChanges": changes})

    def at(self, method, key, uri, line, char):
        self.request("textDocument/" + method, key, {"textDocument": {"uri": uri},
                                                    "position": pos(line, char)})

    def run(self, directory):
        self.request("shutdown", "stop", None)
        self.notify("exit", None)
        frames = bytearray()
        for msg in self.messages:
            body = json.dumps(msg, ensure_ascii=False).encode()
            frames += f"Content-Length: {len(body)}\r\n\r\n".encode() + body
        proc = subprocess.run([SERVER], input=frames, cwd=directory,
                              env={**os.environ, "PATH": "", "XDG_RUNTIME_DIR": str(directory)},
                              capture_output=True, timeout=15, check=True)
        assert not proc.stderr, proc.stderr
        stream = io.BytesIO(proc.stdout)
        responses, diagnostics = {}, []
        while header := stream.readline():
            assert header.startswith(b"Content-Length: ")
            assert stream.readline() == b"\r\n"
            msg = json.loads(stream.read(int(header.split(b":")[1])))
            assert msg["jsonrpc"] == "2.0" and "error" not in msg, msg
            if "id" in msg:
                responses[msg["id"]] = msg["result"]
            else:
                assert msg["method"] == "textDocument/publishDiagnostics"
                diagnostics.append(msg["params"])
        assert responses[0]["capabilities"]["positionEncoding"] == "utf-16"
        assert responses["stop"] is None
        return responses, diagnostics


class LanguageServer(unittest.TestCase):
    def test_buffer_scopes_and_utf16(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            uri = (folder / "новая 🎵.sona").as_uri()
            c = Conversation()
            prefix = 'value = /* 🎵 ё */ '
            source = ('fn half(v) {\r\n  local = v / 2\r\n  ret local\r\n}\r\n'
                      + prefix + 'missing\r\nvoice = tone {}\r\n')
            c.open(uri, source)
            c.at("definition", "local", uri, 2, 7)
            c.at("definition", "param", uri, 1, 10)
            c.at("definition", "tone", uri, 5, 9)
            c.at("completion", "inside", uri, 2, 7)
            c.at("completion", "top", uri, 4, size(prefix))
            span = {"start": pos(4, size(prefix)), "end": pos(4, size(prefix) + 7)}
            c.change(uri, 2, {"range": span, "text": "half(2)"})
            c.change(uri, 3, {"text": "fn edit(p) {\n  earlier = p\n  ret sine("})
            c.at("completion", "typing", uri, 2, 11)
            c.change(uri, 4, {"text": "tempo = 1_Hz"})
            c.notify("textDocument/didClose", {"textDocument": {"uri": uri}})
            results, diags = c.run(folder)
            self.assertEqual(diags[0]["diagnostics"][0]["range"], span)
            self.assertIn("unknown name 'missing'", diags[0]["diagnostics"][0]["message"])
            self.assertEqual(diags[1], {"uri": uri, "version": 2, "diagnostics": []})
            self.assertTrue(diags[2]["diagnostics"])
            self.assertIn("BPM", diags[3]["diagnostics"][0]["message"])
            self.assertEqual(diags[-1]["diagnostics"], [])
            self.assertEqual(results["param"]["range"], {"start": pos(0, 8), "end": pos(0, 9)})
            self.assertEqual(results["local"], {"uri": uri, "range": {"start": pos(1, 2), "end": pos(1, 7)}})
            self.assertTrue(results["tone"]["uri"].endswith("/prelude.sona"))
            self.assertEqual(results["tone"]["range"]["start"]["character"], 5)
            labels = lambda key: {item["label"] for item in results[key]}
            self.assertTrue({"v", "local", "tone", "half"} <= labels("inside"))
            self.assertFalse({"v", "local"} & labels("top"))
            self.assertTrue({"p", "earlier"} <= labels("typing"))
            self.assertEqual(list(folder.iterdir()), [])

    def test_effect_and_object_completions(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            uri = (folder / "beat.sona").as_uri()
            module = (folder / "custom.sona").as_uri()
            c = Conversation()
            c.open(module, "effect chorus(signal, depth = 0.3) { ret signal * depth }")
            c.open(uri, "")
            preface = ("import fx as rack\nimport custom::chorus as widen\n"
                       "room = rack::reverb {}\nbeat = [tone, -]\n")
            examples = {
                "clip": "play clip { | }",
                "effects": "play clip { effects = [ | ] }",
                "prefix": "play clip { effects = [rack::|] }",
                "namespace": "x = rack::|",
                "incomplete": "play clip { effects = [rack::break_stutter { ga|",
                "echo": "play clip { effects = [echo { 30_ms, | }] }",
                "existing": "x = echo { w|et = 0.4, delay = 90_ms }",
                "local": "x = widen { | }",
                "preset": "x = room { | }",
                "pattern": "x = beat { | }",
                "value": "x = echo { wet = | }",
                "shadow": "fn test(echo) { ret echo { | } }",
            }
            for version, (key, example) in enumerate(examples.items(), 2):
                text = preface + example
                left, right = text.split("|")
                c.change(uri, version, {"text": left + right})
                c.at("completion", key, uri, left.count("\n"), size(left.split("\n")[-1]))
            response, _ = c.run(folder)
            items = {key: {x["label"]: x for x in response[key]} for key in examples}
            props = lambda key: {k for k, v in items[key].items() if v["kind"] == 5}
            self.assertEqual(props("clip"), {"par", "seq", "dur", "tempo", "meter", "effects", "length"})
            self.assertTrue({"echo", "rack::distortion", "widen", "room"} <= items["effects"].keys())
            self.assertNotIn("tone", items["effects"])
            self.assertEqual(items["effects"]["room"]["insertText"], "room")
            self.assertEqual(items["prefix"]["reverb"]["insertText"], "reverb {}")
            self.assertIn("wet = 0.35", items["namespace"]["reverb"]["detail"])
            self.assertEqual(props("incomplete"), {"gap", "wet"})
            self.assertEqual(items["incomplete"]["gap"]["detail"], "gap = 32_ms")
            self.assertEqual(props("echo"), {"wet"})
            self.assertEqual(items["echo"]["wet"]["insertText"], "wet = ")
            self.assertEqual(items["existing"]["wet"]["insertText"], "wet")
            self.assertEqual(props("local"), {"depth"})
            self.assertEqual(props("preset"), {"wet"})
            self.assertEqual(props("pattern"), {"length", "effects", "stretch"})
            self.assertNotIn("wet", props("value"))
            self.assertNotIn("wet", props("shadow"))

    def test_synth_imports_and_source_parameters(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            uri = (folder / "patch.sona").as_uri()
            c = Conversation()
            c.open(uri, "")
            preface = ("import synth as s\n"
                       "source pair(freq, phase = 1_rad) { ret s::sine(freq, phase = phase) }\n")
            snippets = {
                "qualified": "x = s::|",
                "oscillator": "x = s::sine(220_Hz, |)",
                "source": "x = pair(220_Hz, |)",
                "voice": "x = s::voice { | }",
            }
            for version, (key, snippet) in enumerate(snippets.items(), 2):
                left, right = (preface + snippet).split("|")
                c.change(uri, version, {"text": left + right})
                c.at("completion", key, uri, left.count("\n"), size(left.split("\n")[-1]))
            responses, _ = c.run(folder)
            labels = {key: {item["label"] for item in responses[key]} for key in snippets}
            self.assertTrue({"sine", "grains", "wavetable", "env"} <= labels["qualified"])
            self.assertIn("phase", labels["oscillator"])
            self.assertIn("phase", labels["source"])
            self.assertTrue({"signal", "envelope", "gain", "length"} <= labels["voice"])

    def test_effect_catalog_import_edit(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            uri = (folder / "beat.sona").as_uri()
            prefix = 'play tone { effects = ['
            source = '// 🎵\r\n' + prefix + '] }'
            c = Conversation()
            c.open(uri, source)
            c.at("completion", "catalog", uri, 1, len(prefix))
            c.change(uri, 2, {"text": source.replace('[]', '[fx::]')})
            c.at("completion", "qualified", uri, 1, len(prefix) + 4)
            c.change(uri, 3, {"text": "fx = kit { wet = 1 }\n" + source})
            c.at("completion", "shadowed", uri, 2, len(prefix))
            c.change(uri, 4, {"text": "k = kit { effects = [] }"})
            c.at("completion", "kit_field", uri, 0, len("k = kit { effects = ["))
            results, _ = c.run(folder)
            items = lambda key: {x["label"]: x for x in results[key]}
            picked = items("catalog")["fx::reverb"]
            self.assertEqual(picked["insertText"], "fx::reverb {}")
            edit, = picked["additionalTextEdits"]
            self.assertEqual(edit, {"range": {"start": pos(0, 0), "end": pos(0, 0)},
                                    "newText": "import fx\r\n"})
            self.assertEqual(items("qualified")["reverb"]["additionalTextEdits"], [edit])
            self.assertNotIn("additionalTextEdits", items("catalog")["echo"])
            self.assertNotIn("fx::reverb", items("shadowed"))
            self.assertIn("tone", items("kit_field"))
            c = Conversation()
            c.open(uri, edit["newText"] + source.replace("[]", "[" + picked["insertText"] + "]"))
            _, diagnostics = c.run(folder)
            self.assertEqual(diagnostics[0]["diagnostics"], [])

    def test_shadowing_kits_and_forward_references(self):
        with tempfile.TemporaryDirectory() as tmp:
            uri = (Path(tmp).resolve() / "scopes.sona").as_uri()
            source = """global = 2
fn scale(global) {
    earlier = global
    global_copy = earlier
    ret global_copy
}
answer = later
later = scale(global = global)
sounds = kit { a = tone {}, b = a }
with sounds as section {
    track = [a, extra]
    extra = b
}
play section::track
"""
            c = Conversation()
            c.open(uri, source)
            c.at("definition", "parameter", uri, 2, 16)
            c.at("completion", "before", uri, 2, 16)
            c.at("definition", "forward", uri, 6, 11)
            c.at("definition", "label", uri, 7, 17)
            c.at("definition", "argument", uri, 7, 26)
            c.at("definition", "previous_field", uri, 8, 32)
            c.at("completion", "context", uri, 10, 13)
            c.at("definition", "opened_field", uri, 11, 12)
            c.at("definition", "export", uri, 13, 17)
            c.at("completion", "outside", uri, 13, 5)
            result, diagnostics = c.run(tmp)
            self.assertEqual(diagnostics[0]["diagnostics"], [])
            for key, expected in {
                "parameter": pos(1, 9), "forward": pos(7, 0), "label": pos(1, 9),
                "argument": pos(0, 0), "previous_field": pos(8, 15),
                "opened_field": pos(8, 28), "export": pos(10, 4),
            }.items():
                self.assertEqual(result[key]["range"]["start"], expected, key)
            self.assertFalse({"earlier", "global_copy"} & {x["label"] for x in result["before"]})
            self.assertTrue({"a", "b", "extra"} <= {x["label"] for x in result["context"]})
            self.assertFalse({"a", "b", "extra", "earlier"} & {x["label"] for x in result["outside"]})

    def test_imports_and_unsaved_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            uri = (folder / "beat.sona").as_uri()
            kits = (folder / "kits.sona").as_uri()
            example = Path(__file__).resolve().parents[2] / "examples" / "beat.sona"
            c = Conversation()
            c.open(uri, example.read_text())
            c.at("definition", "bd", uri, 3, 17)
            c.change(uri, 2, {"text": "import drums::studio\nplay [studio::"})
            c.at("completion", "kit", uri, 1, len("play [studio::"))
            c.change(uri, 3, {"text": "import kits as bank\nplay bank::hit"})
            c.open(kits, "hit = tone {}")
            c.at("definition", "hit", uri, 1, 12)
            c.change(kits, 2, {"text": "hit = missing"})
            c.change(kits, 3, {"text": "hit = tone {}"})
            c.notify("textDocument/didClose", {"textDocument": {"uri": kits}})
            response, diagnostics = c.run(folder)
            changes = [d["diagnostics"] for d in diagnostics if d["uri"] == uri]
            self.assertEqual(changes[0], [])
            self.assertTrue(response["bd"]["uri"].endswith("/drums.sona"))
            self.assertEqual({x["label"] for x in response["kit"]}, {"bd","tick","kicks","deep_kick","dry_kick"})
            self.assertEqual(response["hit"], {"uri": kits, "range": {"start": pos(0, 0), "end": pos(0, 3)}})
            self.assertTrue(changes[2])
            self.assertEqual(changes[3], [])
            self.assertIn("missing", changes[4][0]["message"])
            self.assertEqual(changes[4][0]["range"]["start"], pos(0, 7))
            self.assertEqual(changes[5], [])
            self.assertIn("cannot open", changes[6][0]["message"])


if __name__ == "__main__":
    unittest.main()
