# SPDX-License-Identifier: MIT
"""Offline contracts for release jobs, including their failure paths."""
import ast
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = ROOT / ".github/workflows/release-firmware.yml"
TOOLS = ROOT / "tools/firmware"
PLATFORMS = {"esp_idf": 7, "beken": 2, "rv1106": 1}
IMAGE = "ghcr.io/tangeai/builder@sha256:" + "a" * 64


def parse_workflow(text):
    """Read only the block mappings, step lists, anchors and scalars used here.

    Fail on other layouts. actionlint checks full Actions and YAML syntax separately.
    """
    lines = []
    literal_indent = None
    for line in text.splitlines():
        if literal_indent is not None:
            if line.startswith(" " * literal_indent):
                lines.append((literal_indent, line[literal_indent:]))
                continue
            literal_indent = None
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        indent = len(line) - len(line.lstrip(" "))
        value = line[indent:]
        if value.startswith("- ") and ": " in value:
            lines.append((indent, "-"))
            indent += 2
            value = value[2:]
        lines.append((indent, value))
        if value.endswith(": |"):
            literal_indent = indent + 2

    anchors = {}
    index = 0

    def scalar(value):
        if value.startswith("*"):
            return anchors[value[1:]]
        if value.startswith("[") and value.endswith("]"):
            return [scalar(item.strip()) for item in value[1:-1].split(",")]
        if value.startswith(("'", '"')) or value.isdecimal():
            return ast.literal_eval(value)
        if value in ("true", "false"):
            return value == "true"
        if value.startswith(("{", "[", "|", ">")):
            raise ValueError(f"unsupported workflow value: {value}")
        return value

    def block(indent):
        nonlocal index
        if index == len(lines) or lines[index][0] != indent:
            raise ValueError("missing workflow block")
        sequence = lines[index][1].split()[0] == "-"
        result = [] if sequence else {}
        while index < len(lines) and lines[index][0] >= indent:
            depth, item = lines[index]
            index += 1
            if depth != indent or (item.split()[0] == "-") != sequence:
                raise ValueError(f"unexpected indentation or item: {item}")
            if sequence:
                value = item[1:].strip()
            else:
                key, colon, value = item.partition(":")
                key = scalar(key.strip())
                if not colon or key in result:
                    raise ValueError(f"missing colon or duplicate key: {key}")
                value = value.strip()
            if value == "|":
                body = []
                while index < len(lines) and lines[index][0] > indent:
                    depth, line = lines[index]
                    body.append(" " * (depth - indent - 2) + line)
                    index += 1
                parsed = "\n".join(body) + "\n"
            elif value.startswith("&"):
                name = value[1:]
                if name in anchors:
                    raise ValueError(f"duplicate anchor: {name}")
                anchors[name] = parsed = block(indent + 2)
            else:
                parsed = scalar(value) if value else block(indent + 2)
            if sequence:
                result.append(parsed)
            else:
                result[key] = parsed
        return result

    return block(0)


def scripts(job):
    return "\n".join(step.get("run", "") for step in job["steps"])


class WorkflowTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = WORKFLOW.read_text(encoding="utf-8")
        cls.workflow = parse_workflow(cls.text)
        cls.jobs = cls.workflow["jobs"]

    def test_events_permissions_and_shell(self):
        for duplicate in ("on: push\n'on': push", "jobs:\n  publish: 1\n  publish: 2",
                          "steps:\n  - run: |\n      echo example\n    run: 2"):
            with self.assertRaisesRegex(ValueError, "duplicate key"):
                parse_workflow(duplicate)
        events = self.workflow["on"]
        self.assertEqual(set(events), {"workflow_dispatch", "push"})
        self.assertEqual(events["push"]["tags"], ["v[0-9]+.[0-9]+.[0-9]+*"])
        inputs = events["workflow_dispatch"]["inputs"]
        self.assertTrue(inputs["version"]["required"])
        self.assertEqual(inputs["version"]["type"], "string")
        for key in ("dry_run", "prerelease"):
            self.assertEqual(inputs[key]["type"], "boolean")
            self.assertIs(inputs[key]["default"], True)
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        for name, job in self.jobs.items():
            with self.subTest(job=name):
                self.assertGreater(job.get("timeout-minutes", 0), 0)
                self.assertLessEqual(job["timeout-minutes"], 90)
            expected = {"contents": "write" if name == "publish" else "read"}
            if name in ("build-beken", "build-rv1106"):
                expected["packages"] = "read"
            self.assertEqual(job.get("permissions", self.workflow["permissions"]), expected)
            self.assertNotIn("$" + "{{", scripts(job))
            for step in job["steps"]:
                if "run" in step:
                    subprocess.run(["bash", "-n"], input=step["run"], text=True, encoding="utf-8", check=True)

    def test_matrix_and_artifact_isolation(self):
        prep = scripts(self.jobs["prepare"])
        self.assertIn('release_verify.py matrix --version "$VERSION" --json', prep)
        plan = json.loads(subprocess.check_output(
            [sys.executable, TOOLS / "release_verify.py", "matrix", "--version", "3.1.0-rc.1"]))
        self.assertEqual(len(plan["expected_assets"]), 12)
        for platform, count in PLATFORMS.items():
            rows = plan["matrix"][platform]["include"]
            self.assertEqual(len(rows), count)
            for row in rows:
                self.assertNotIn(row["board_id"], self.text)
            job = self.jobs["build-" + platform.replace("_", "-")]
            self.assertIn("needs.prepare.outputs." + platform, job["strategy"]["matrix"])
            self.assertNotIn("if", job)
            self.assertNotIn("continue-on-error", job)
            run = scripts(job)
            if platform != "esp_idf":
                self.assertLess(run.index("release_ci.py image"), run.index("docker login"))
                self.assertIn("GHCR_PULL_TOKEN", str(job))
            self.assertIn("age -r", run)
            uploads = [s["with"] for s in job["steps"] if "upload-artifact" in s.get("uses", "")]
            self.assertEqual([u["path"] for u in uploads], ["public/", "*.tar.gz.age"])
            self.assertTrue(uploads[0]["name"].startswith("release-public-"))
            self.assertTrue(uploads[1]["name"].startswith("release-symbols-"))
            self.assertEqual(uploads[1]["retention-days"], 7)

    def test_verify_and_publish(self):
        verify = self.jobs["verify"]
        self.assertEqual(set(verify["needs"]), {"prepare", "build-esp-idf", "build-beken", "build-rv1106"})
        run = scripts(verify)
        self.assertLess(run.index("release_verify.py checksums"), run.index("release_verify.py verify"))
        for part in ('--release-title "$TAG"', "--notes-file", "--markdown", "GITHUB_STEP_SUMMARY",
                     "shasum -a 256 -c", "pipefail"):
            self.assertIn(part, run)
        publish = self.jobs["publish"]
        self.assertEqual(publish["if"], "needs.verify.result == 'success' && needs.prepare.outputs.dry_run == 'false'")
        self.assertIn('all(.[]; .result == "success")', run)
        symbols, = [s["with"] for s in verify["steps"] if s.get("with", {}).get("name") == "verified-symbols"]
        self.assertEqual((symbols["path"], symbols["retention-days"]), ("encrypted/", 90))
        self.assertNotIn("symbols", str(publish))
        run = scripts(publish)
        for part in ('--title "$TAG"', "--draft", "--prerelease", "isDraft", "tagName", "assets"):
            self.assertIn(part, run)
        for part in ("--latest", ".elf", ".map", "XiaoTai"):
            self.assertNotIn(part, run)

    def test_image_rejection(self):
        for ref in ("", "ghcr.io/tangeai/image:latest", IMAGE.replace("tangeai/", "other/"),
                    IMAGE[:-1], IMAGE + "\n", IMAGE + " --privileged", IMAGE):
            result = subprocess.run([sys.executable, TOOLS / "release_ci.py", "image"],
                                    env=dict(os.environ, IMAGE=ref, IMAGE_VAR="BUILDER"),
                                    text=True, encoding="utf-8", capture_output=True)
            self.assertEqual(result.returncode == 0, ref == IMAGE, result.stderr)
            if ref != IMAGE:
                self.assertIn("BUILDER", result.stderr)

    def test_prepare_dispatch(self):
        script = scripts(self.jobs["prepare"])
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "outputs"
            for version in ("", "v3.1.0", "3.1.0 ", "3.01.0", "3.1.0\nbad=1",
                            "3.1.0-dev", "3.1.0-rc.1"):
                output.write_text("", encoding="utf-8")
                env = dict(os.environ, VERSION=version, GITHUB_EVENT_NAME="workflow_dispatch",
                           DRY_RUN="true", PRERELEASE="true", GITHUB_OUTPUT=str(output), RUNNER_TEMP=tmp)
                result = subprocess.run(["bash", "-eo", "pipefail", "-c", script], cwd=ROOT,
                                        env=env, capture_output=True, text=True, encoding="utf-8")
                self.assertEqual(result.returncode == 0, version == "3.1.0-rc.1", result.stderr)
            values = dict(line.split("=", 1) for line in output.read_text(encoding="utf-8").splitlines())
            self.assertEqual(values["tag"], "v3.1.0-rc.1")
            self.assertEqual(values["dry_run"], "true")
            self.assertEqual(len(json.loads(values["expected_assets"])), 12)


    def test_annotated_tag_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").symlink_to(ROOT / "tools", target_is_directory=True)
            env = dict(os.environ, GITHUB_EVENT_NAME="push", GITHUB_REF_TYPE="tag",
                       GITHUB_OUTPUT=str(root / "outputs"), RUNNER_TEMP=tmp)
            def git(*args):
                subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.org",
                                *args], cwd=root, check=True, capture_output=True)
            git("init")
            git("commit", "--allow-empty", "-m", "test")
            git("tag", "v3.1.0")
            git("tag", "-a", "v3.1.0-rc.1", "-m", "candidate")
            git("tag", "-a", "v3.1.1", "-m", "stable")
            for tag in ("v3.1.0", "v3.1.0-rc.1", "v3.1.1"):
                (root / "outputs").write_text("", encoding="utf-8")
                result = subprocess.run(["bash", "-ec", scripts(self.jobs["prepare"])],
                                        cwd=root, env=dict(env, REF_NAME=tag), capture_output=True, text=True, encoding="utf-8")
                if tag == "v3.1.0":
                    self.assertNotEqual(result.returncode, 0)
                    continue
                self.assertEqual(result.returncode, 0, result.stderr)
                values = (root / "outputs").read_text(encoding="utf-8").splitlines()
                self.assertIn("dry_run=false", values)
                self.assertIn("prerelease=" + str("-" in tag).lower(), values)

    def test_missing_symbols_and_duplicate_public_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            public = root / "incoming/release-public-sample"
            symbols = root / "incoming/release-symbols-sample"
            public.mkdir(parents=True)
            symbols.mkdir()
            (public / "app.bin").write_bytes(b"firmware")
            def collect():
                return subprocess.run([sys.executable, TOOLS / "release_ci.py", "collect"], cwd=root,
                                      env=dict(os.environ, BOARDS=json.dumps({"sample": ["app.bin"]})),
                                      capture_output=True, text=True, encoding="utf-8")
            (public / "foreign.bin").touch()
            self.assertIn("wrong public inventory", collect().stderr)
            (public / "foreign.bin").unlink()
            (root / "public").rmdir()
            (root / "encrypted").rmdir()
            self.assertIn("wrong symbols inventory", collect().stderr)

    def test_full_verify_with_synthetic_board_artifacts(self):
        import shutil
        if not shutil.which("shasum"):
            self.skipTest("needs runner tool shasum")
        sys.path.insert(0, str(ROOT / "tools/tests"))
        import test_release_verify as fixtures

        version = "3.1.0-rc.1"
        registry = fixtures.board_registry.load_boards(ROOT)
        plan = fixtures.release_verify.release_plan(registry, version)
        boards = {row["board_id"]: row["assets"] for group in plan["matrix"].values()
                  for row in group["include"]}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").symlink_to(ROOT / "tools", target_is_directory=True)
            for board in registry:
                if board.id not in boards:
                    continue
                public = root / "incoming" / ("release-public-" + board.id)
                symbols = root / "incoming" / ("release-symbols-" + board.id)
                public.mkdir(parents=True)
                symbols.mkdir()
                (symbols / (board.id + ".tar.gz.age")).write_bytes(b"age-encryption.org/v1\nfixture")
                if board.data["platform"] == "esp-idf":
                    payloads = fixtures.esp_files(board, version)
                elif board.data["platform"] == "beken":
                    payloads = {"_all-app.bin": fixtures.beken(version)}
                else:
                    payloads = {"_usb.zip": fixtures.usb(version)}
                for suffix, data in payloads.items():
                    (public / f"v{version}_{board.id}{suffix}").write_bytes(data)
            env = dict(os.environ, VERSION=version, TAG="v" + version, BOARDS=json.dumps(boards),
                       GITHUB_SHA="a" * 40, GITHUB_REPOSITORY="sample/repo", GITHUB_STEP_SUMMARY="step.md")
            run = self.jobs["verify"]["steps"][-4]["run"]
            result = subprocess.run(["bash", "-ec", run], cwd=root, env=env, capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS", (root / "step.md").read_text(encoding="utf-8"))
            self.assertEqual(sorted(p.name for p in (root / "public").iterdir()), plan["expected_assets"])
            self.assertEqual(len(list((root / "encrypted").iterdir())), 10)
            # tee may succeed even when the verifier reports an invalid tag.
            verify = run[run.index("python3 tools/firmware/release_verify.py verify"):]
            result = subprocess.run(["bash", "-eo", "pipefail", "-c", verify], cwd=root,
                                    env=dict(env, TAG="v3.1.0"), capture_output=True, text=True, encoding="utf-8")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("FAIL", (root / "step.md").read_text(encoding="utf-8"))

    def test_draft_only_with_mock_github(self):
        import shutil
        if not shutil.which("jq") or not shutil.which("shasum"):
            self.skipTest("needs runner tools jq and shasum")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            public = root / "public"
            public.mkdir()
            tag = "v3.1.0"
            records = []
            for i in range(11):
                path = public / f"{tag}_{i}.bin"
                path.write_bytes(bytes([i]))
                records.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n")
            (public / f"{tag}_SHA256SUMS.txt").write_text("".join(records), encoding="utf-8")
            names = sorted(p.name for p in public.iterdir())
            assets = [dict(name=name, state="uploaded",
                           digest="sha256:" + hashlib.sha256((public / name).read_bytes()).hexdigest())
                      for name in names]
            view = dict(isDraft=True, name=tag, tagName=tag, isPrerelease=True, assets=assets)
            mock = r"""
            sleep() { echo "$1" >> delays; }
            gh() {
              echo "$*" >> calls
              case "$1 $2" in
                'api --paginate') echo "$RELEASES" ;;
                'release view')
                  if [[ "$*" == *--jq* ]]; then echo true
                  elif [[ ! -e delays ]]; then echo "$VIEW" | jq '.assets = []'
                  elif [[ $(wc -l < delays) -eq 1 ]]; then echo "$VIEW" | jq '.assets[0].digest = null'
                  else echo "$VIEW"; fi ;;
                'release edit'|'release create'|'release upload') return 0 ;;
                *) return 1 ;;
              esac
            }
            """
            for draft, action, stale in ((False, None, False), (True, "edit", False),
                                         (None, "create", False), (True, "edit", True)):
                (root / "delays").unlink(missing_ok=True)
                existing = [] if draft is None else [dict(tag_name=tag, draft=draft, assets=[])]
                response = dict(view, assets=[dict(a, digest=None) for a in assets]) if stale else view
                env = dict(os.environ, GH_REPO="sample/repo", TAG=tag, PRERELEASE="true", GITHUB_SHA="a" * 40,
                           EXPECTED=json.dumps(names), RELEASES=json.dumps([existing]), VIEW=json.dumps(response))
                (root / "calls").write_text("", encoding="utf-8")
                result = subprocess.run(["bash", "-ec", mock + scripts(self.jobs["publish"])],
                                        cwd=root, env=env, capture_output=True, text=True, encoding="utf-8")
                calls = (root / "calls").read_text(encoding="utf-8")
                if action:
                    self.assertEqual(result.returncode == 0, not stale, result.stderr)
                    self.assertIn(f"release {action} {tag} --draft --title {tag} ", calls)
                    self.assertEqual(calls.count(f"release {action} "), 1)
                    self.assertEqual(calls.count("release upload"), 1)
                    delays = (root / "delays").read_text(encoding="utf-8").splitlines()
                    self.assertEqual(delays, ["1", "2", "4", "8"] if stale else ["1", "2"])
                else:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertNotIn("release ", calls)


class BuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with patch.object(sys, "path", [str(TOOLS), *sys.path]):
            import release_build
        cls.build = release_build

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.output = self.root / "firmware.bin"
        (self.root / "first").write_bytes(b"abc")
        (self.root / "second").write_bytes(b"DE")
        (self.root / "empty").touch()

    def merge(self, files):
        (self.root / "flasher_args.json").write_text(json.dumps({"flash_files": files}), encoding="utf-8")
        self.build.merge(self.root, self.output)

    def test_merge_orders_and_pads_segments(self):
        self.merge({"0xa": "second", "2": "first"})
        self.assertEqual(self.output.read_bytes(), b"\xff\xffabc" + b"\xff" * 5 + b"DE")

    def test_reject_invalid_flash_without_partial_output(self):
        for files in ({}, {"0": "first", "3": "empty"}, {"0": "first", "2": "second"},
                      {"0x2000001": "first"}):
            with self.subTest(files=files):
                self.output.unlink(missing_ok=True)
                with self.assertRaises(ValueError):
                    self.merge(files)
                self.assertFalse(self.output.exists())

    def test_atomic_replace_preserves_previous_file_on_failure(self):
        self.output.write_bytes(b"previous")
        (self.root / "flasher_args.json").touch()
        before = set(self.root.iterdir())
        with patch.object(os, "replace", side_effect=OSError("interrupted")) as replace:
            with self.assertRaisesRegex(OSError, "interrupted"):
                self.merge({"0": "first"})
            replace.assert_called_once()
        self.assertEqual(set(self.root.iterdir()), before)
        self.assertEqual(self.output.read_bytes(), b"previous")

    def test_main_rejects_wrong_matrix_and_public_inventory(self):
        version = "3.1.0-rc.1"
        boards = self.build.board_registry.load_boards(ROOT)
        row = self.build.release_plan(boards, version)["matrix"]["esp_idf"]["include"][0]
        public = self.root / "public"
        with (patch.multiple(self.build, ROOT=self.root, PUBLIC=public, SYMBOLS=self.root / "symbols"),
              patch.object(self.build.board_registry, "load_boards", return_value=boards),
              patch.object(self.build, "esp") as build,
              patch.object(os, "chdir"),
              patch.object(subprocess, "check_output", return_value="a" * 40),
              patch.dict(os.environ, VERSION=version, IMAGE=IMAGE)):
            os.environ["ROW"] = json.dumps(dict(row, assets=["foreign.bin"]))
            with self.assertRaisesRegex(ValueError, "matrix"):
                self.build.main()
            build.assert_not_called()
            self.assertFalse((self.root / "VERSION").exists())
            os.environ["ROW"] = json.dumps(row)
            build.side_effect = lambda *_: (public / "unexpected.elf").touch()
            with self.assertRaisesRegex(ValueError, "inventory"):
                self.build.main()
            build.assert_called_once()
            self.assertFalse((self.root / "symbols/release-receipt.json").exists())


class EncodingTests(unittest.TestCase):
    def test_explicit_utf8_for_text_io(self):
        missing = []
        for file in (Path(__file__), TOOLS / "release_ci.py", TOOLS / "release_build.py"):
            for call in ast.walk(ast.parse(file.read_text(encoding="utf-8"))):
                if not isinstance(call, ast.Call):
                    continue
                name = ast.unparse(call.func)
                kwargs = {kw.arg: getattr(kw.value, "value", None) for kw in call.keywords}
                if name == "open" or name.endswith(".open"):
                    pos = 1 if name == "open" else 0
                    mode = kwargs.get("mode", getattr(call.args[pos], "value", "") if len(call.args) > pos else "")
                    if isinstance(mode, str) and "b" in mode:
                        continue
                elif not (name.endswith((".read_text", ".write_text")) or
                          (name.startswith("subprocess.") and kwargs.get("text"))):
                    continue
                if kwargs.get("encoding") != "utf-8":
                    missing.append(f"{file.name}:{call.lineno}")
        self.assertEqual(missing, [])


class RecipeTests(unittest.TestCase):
    def test_beken_patch_lock(self):
        base = ROOT / "platforms/beken/tools"
        patches = sorted((base / "patches").glob("*.patch"))
        self.assertEqual(len(patches), 27)
        sums = "".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(base).as_posix()}\n"
                       for p in [base / "build.sh", *patches])
        recipe = (TOOLS / "containers/bk7258/Dockerfile").read_text(encoding="utf-8")
        self.assertIn(hashlib.sha256(sums.encode()).hexdigest(), recipe)
        self.assertNotIn("--branch", recipe)

    def test_builder_refuses_dirty_tree_before_docker(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "tools/firmware/containers/build.sh"
            script.parent.mkdir(parents=True)
            script.write_bytes((TOOLS / "containers/build.sh").read_bytes())
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            result = subprocess.run(["bash", "-c", 'docker() { echo invoked; }; source "$0" rv1106', str(script)],
                                    cwd=root, capture_output=True, text=True, encoding="utf-8")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("dirty", result.stderr)
            self.assertNotIn("invoked", result.stdout)

    def test_pinned_builders(self):
        for platform, commit in (("bk7258", "398cab28b938e69ba2071a597daf00845dd080b6"),
                                 ("rv1106", "824b817f889c2cbff1d48fcdb18ab494a68f69d1")):
            recipe = (TOOLS / "containers" / platform / "Dockerfile").read_text(encoding="utf-8")
            self.assertIn(commit, recipe)
            self.assertNotIn("/" + "Users/", recipe)
            self.assertNotRegex(recipe, r"(?i)(token|password|private_key)\s*=|gh[pousr]_")
            self.assertIn("sha256", recipe)
            self.assertIn("tirtc_sources.py", recipe)


if __name__ == "__main__":
    unittest.main()
