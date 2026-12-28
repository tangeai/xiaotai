# SPDX-License-Identifier: MIT
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CHECK = ROOT / "tools/diagnostics/thread_inventory.py"
SOURCE = """
#include "config.h"
// pthread_create(&id, NULL, ghost, NULL);
const char *example = "xTaskCreate(fake)";
void start(void) {
    const xiaotai_task_config_t cfg = {
        .name = "reader", .entry = run, .priority = BASE + 1U,
        .stack_bytes = external ? STACK : 3072U,
    };
    xiaotai_task_create(/* comment */ &cfg, &worker);
}
"""


class ThreadRegistry(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "common/work.c"
        self.source.parent.mkdir()
        self.source.write_text(SOURCE)
        self.header = self.root / "common/config.h"
        self.header.write_text("#define STACK (4U * 1024U)\nenum { BASE = 3 };\n")
        self.record = dict(source="common/work.c", layer="common", api="xiaotai_task_create",
                           name="reader", entry="run", priority=4, stack_bytes="external ? 4096 : 3072",
                           condition="enabled")

    def check(self, records, status):
        (self.root / "common/threads.json").write_text(json.dumps({"threads": records}))
        result = subprocess.run([sys.executable, CHECK, "--root", self.root], capture_output=True, text=True)
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        return result.stderr

    def test_ui_and_input_must_run_below_media(self):
        for ui, layer, audio, media_layer in (
                ("app/ui.c", "1", "core/media/pipeline.c", "4b"),
                ("hal/src/live_display.c", "5", "port/beken/pcm.c", "7")):
            for priority in (3, 4, 5):
                records = []
                for path, group, value in ((ui, layer, priority), (audio, media_layer, 4)):
                    target = self.root / path
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_text(SOURCE.replace("BASE + 1U", str(value)))
                    records.append(dict(self.record, source=path, layer=group, priority=value))
                errors = self.check([self.record, *records], int(priority >= 4))
                if priority >= 4:
                    self.assertIn("priority inversion", errors)
                    self.assertIn(ui, errors)
                    self.assertIn(audio, errors)
            for row in records:
                (self.root / row["source"]).unlink()

    def test_production_registry(self):
        subprocess.run([sys.executable, CHECK], check=True)

    def test_source_scope_and_comments(self):
        for path in ("product/a.c", "common/tests/a.c", "firmware/esp-idf/esp32s3/old.c",
                     "port/byle/a.c", "core/vendor/a.c"):
            target = self.root / path
            target.parent.mkdir(parents=True)
            target.write_text("pthread_create(&id, NULL, fake, NULL);")
        self.check([self.record], 0)

    def test_missing_stale_duplicate_and_invalid_records(self):
        self.assertIn("unregistered", self.check([], 1))
        self.assertIn("duplicate", self.check([self.record] * 2, 1))
        self.assertIn("condition", self.check([dict(self.record, condition="")], 1))
        self.source.write_text(SOURCE.replace("xiaotai_task_create(/* comment */ &cfg, &worker);", ""))
        self.assertIn("stale", self.check([self.record], 1))

    def test_detect_changed_constants_and_duplicate_call(self):
        self.header.write_text("#define STACK 8192U\nenum { BASE = 4 };\n")
        errors = self.check([self.record], 1)
        for detail in ("stack_bytes", "8192", "priority", "common/work.c:"):
            self.assertIn(detail, errors)
        self.source.write_text(SOURCE.replace("&worker);", "&worker); xiaotai_task_create(&cfg, &other);"))
        self.assertIn("duplicate", self.check([self.record], 1))

    def test_native_calls_and_inline_scopes(self):
        self.source.write_text("""
        xTaskCreatePinnedToCore(tx, "tx", 4096, arg(a,b), 3, NULL, 0);
        pthread_attr_setstacksize(&attr, 64U * 1024);
        pthread_create(&id, &attr, rx, NULL);
        xiaotai_scope_start(&scope, &(const xiaotai_task_config_t){
            .name = "scope", .entry = worker, .stack_bytes = 5120, .priority = 2});
        """)
        records = [dict(self.record, api="xTaskCreatePinnedToCore", name="tx", entry="tx",
                        stack_bytes=4096, priority=3),
                   dict(self.record, api="pthread_create", name="rx", entry="rx",
                        stack_bytes=65536, priority="OS default"),
                   dict(self.record, api="xiaotai_scope_start", name="scope", entry="worker",
                        stack_bytes=5120, priority=2)]
        self.check(records, 0)
        self.source.write_text(self.source.read_text().replace("64U", "128U").replace("4096", "8192"))
        self.assertEqual(self.check(records, 1).count("stack_bytes"), 2)

    def test_forwarding_task_keeps_wrapper_entry_and_inherits_budget(self):
        self.source.write_text("""
        xiaotai_task_config_t wrapped = *config;
        wrapped.entry = bridge;
        xiaotai_task_create(&wrapped, &task);
        """)
        row = dict(self.record, name="config->name", entry="bridge",
                   stack_bytes="config->stack_bytes", priority="config->priority")
        self.check([row], 0)
        self.source.write_text(self.source.read_text().replace("bridge;", "bridge; wrapped.priority = 1;"))
        self.assertIn("reassigned", self.check([row], 1))

    def test_configuration_overrides_and_local_limits(self):
        self.source.write_text("""
        size_t stack = config->stack_bytes;
        if (stack < 256U * 1024U) stack = 256U * 1024U;
        pthread_attr_setstacksize(&attr, stack);
        pthread_create(&thread, &attr, receive, NULL);
        """)
        row = dict(self.record, name="receive", entry="receive", api="pthread_create",
                   stack_bytes=["config->stack_bytes", 262144], priority="OS default")
        self.check([row], 0)
        self.source.write_text(self.source.read_text().replace("256U", "512U"))
        self.assertIn("524288", self.check([row], 1))

    def test_only_fold_complete_integer_expressions(self):
        for expression, expected in (
                ("to_prio(4)", "to_prio(4)"), ("align_up(4096)", "align_up(4096)"),
                ("to_prio(4, limit(2))", "to_prio(4, limit(2))"),
                ("1 + 2 * 3 * 4", 25), ("1024 - 512 + 256", 768),
                ("(BASE + 1U) * (0x100UL - 16)", 960),
                ("x * 2 + 3", "x * 2 + 3"), ("x / 2 * 3", "x / 2 * 3"),
                ("4 ** 2", "4 ** 2"), ("8 / 2 + 3", "8 / 2 + 3")):
            with self.subTest(expression=expression):
                self.source.write_text(SOURCE.replace("BASE + 1U", expression))
                self.check([dict(self.record, priority=expected)], 0)

    def test_macro_expansion_precedes_arithmetic(self):
        self.header.write_text("#define STACK 4096\n#define OFFSET 1U + 2U\n")
        self.source.write_text(SOURCE.replace("BASE + 1U", "3 * OFFSET"))
        self.check([dict(self.record, priority=5)], 0)

    def test_pthread_stack_is_independent_of_return_check(self):
        row = dict(self.record, api="pthread_create", name="rx", entry="rx",
                   stack_bytes=65536, priority="OS default")
        for statement in ("CALL;", "if (CALL == 0) ready();", "if (CALL != 0) return;", "if (CALL) return;"):
            with self.subTest(statement=statement):
                call = "pthread_attr_setstacksize(&attr, (STACK * (8U + 8U)))"
                self.source.write_text(statement.replace("CALL", call) + """
                    pthread_attr_setstacksize(&other, 2048);
                    pthread_create(&id, &attr, rx, NULL);
                """)
                self.check([row], 0)
                self.source.write_text(self.source.read_text().replace("8U + 8U", "8U + 4U"))
                self.assertIn("49152", self.check([row], 1))

    def test_pthread_nested_arguments_and_last_matching_attribute(self):
        self.source.write_text("""
        pthread_attr_setstacksize(&attr, 2048);
        if (pthread_attr_setstacksize(& attr, align_up(4096, 16))) return;
        const char *note = "pthread_attr_setstacksize(&attr, 1024);";
        pthread_create(&id, &attr, rx, NULL);
        """)
        self.check([dict(self.record, api="pthread_create", name="rx", entry="rx",
                         stack_bytes="align_up(4096, 16)", priority="OS default")], 0)

    def test_pthread_stack_is_copied_at_setter(self):
        self.source.write_text("""
        size_t stack = STACK;
        if (pthread_attr_setstacksize(&attr, stack)) return;
        stack = 8192;
        pthread_create(&id, &attr, rx, NULL);
        """)
        self.check([dict(self.record, api="pthread_create", name="rx", entry="rx",
                         stack_bytes=4096, priority="OS default")], 0)

    def test_locals_and_attributes_do_not_leak_between_functions(self):
        self.source.write_text("""
        void old(void) { size_t stack = 8192; pthread_attr_setstacksize(&attr, stack); }
        void start(size_t stack) {
            const char *note = "}";
            if (ready()) {
                xTaskCreate(tx, "tx", stack, NULL, 3, NULL);
                pthread_create(&id, &attr, rx, NULL);
            }
        }
        """)
        self.check([dict(self.record, api="xTaskCreate", name="tx", entry="tx",
                         stack_bytes="stack", priority=3),
                    dict(self.record, api="pthread_create", name="rx", entry="rx",
                         stack_bytes="OS default", priority="OS default")], 0)

    def test_reassigned_config_cannot_use_stale_initializer(self):
        for change in ("cfg.entry = other;", "cfg.stack_bytes += 1024;", "cfg.priority <<= 1;"):
            with self.subTest(change=change):
                source = SOURCE.replace("const xiaotai_task_config_t", "xiaotai_task_config_t")
                self.source.write_text(source.replace("xiaotai_task_create", change + " xiaotai_task_create"))
                self.assertIn("reassigned", self.check([self.record], 1))

    def test_rtos_thread_argument_order_and_drift(self):
        self.source.write_text('rtos_create_sram_thread(&id, BASE, "rx", run, STACK, ctx);')
        row = dict(self.record, api="rtos_create_sram_thread", name="rx", priority=3, stack_bytes=4096)
        self.check([row], 0)
        self.header.write_text("#define STACK 8192U\nenum { BASE = 5 };\n")
        errors = self.check([row], 1)
        self.assertIn("priority: registered 3, source 5", errors)
        self.assertIn("stack_bytes: registered 4096, source 8192", errors)


if __name__ == "__main__":
    unittest.main()
