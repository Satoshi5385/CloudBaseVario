import tempfile
import unittest
from pathlib import Path

from tests.check_coding_rules import audit_source_tree, sanitize_c_source


PROJECT_ROOT = Path(__file__).resolve().parents[1]


class CodingRulesTests(unittest.TestCase):
    def test_header_returns_are_not_public_declarations(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "sample.h").write_text(
                "#pragma once\n"
                "#include <stdint.h>\n"
                "/** Read the configured interval. */\n"
                "int64_t interval_us(void);\n"
                "/** Select the timeout. */\n"
                "static inline int64_t timeout_us(int use_default) {\n"
                "    if (use_default) {\n"
                "        return INT64_C(3000000);\n"
                "    }\n"
                "    return interval_us();\n"
                "}\n",
                encoding="utf-8",
            )
            self.assertEqual([], audit_source_tree(root))

    def test_header_requires_doxygen_for_each_public_declaration(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "sample.h").write_text(
                "#pragma once\n"
                "/** Read the value. */\n"
                "int read_value(void);\n"
                "void reset_value(void);\n",
                encoding="utf-8",
            )
            violations = audit_source_tree(root)
        self.assertEqual(
            [(4, "public function lacks Doxygen comment")],
            [(v.line, v.message) for v in violations],
        )

    def test_layer_dependencies_follow_relative_paths_and_ignore_comments(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "domain" / "SRC"
            (root / "domain" / "nested").mkdir(parents=True)
            (root / "platform").mkdir()
            (root / "domain/nested/sample.c").write_text(
                '/*\n#include "app/ignored.h"\n*/\n'
                '#include "../../platform/board.h"\n'
                '#include <host/ble_gap.h>\n'
                '#include "../battery_level.h"\n',
                encoding="utf-8",
            )
            (root / "platform/sample.c").write_text(
                '#include "../app/startup.h"\n'
                '#include "domain/system_policy.h"\n'
                '#include <freertos/FreeRTOS.h>\n',
                encoding="utf-8",
            )
            violations = audit_source_tree(root)
        self.assertEqual(
            [(4, "domain depends on ../../platform/board.h"),
             (5, "domain depends on host/ble_gap.h"),
             (1, "platform depends on ../app/startup.h")],
            [(v.line, v.message) for v in violations],
        )

    def test_project_owned_c_source_complies(self):
        violations = audit_source_tree(PROJECT_ROOT / "SRC")
        messages = [violation.format(PROJECT_ROOT) for violation in violations]
        self.assertEqual([], messages, "\n" + "\n".join(messages))

    def test_lexer_ignores_comments_strings_and_character_literals(self):
        source = "// ? ++\nconst char *text = \"? --\";\nchar value = '?';\n"
        sanitized = sanitize_c_source(source)
        self.assertNotIn("?", sanitized)
        self.assertNotIn("++", sanitized)
        self.assertNotIn("--", sanitized)

    def test_checker_accepts_macro_ternary_and_rejects_source_ternary(self):
        with tempfile.TemporaryDirectory() as directory:
            source_root = Path(directory) / "SRC"
            source_root.mkdir()
            path = source_root / "sample.c"
            path.write_text(
                "#define MINIMUM(a, b) ((a) < (b) ? (a) : (b))\n"
                "int32_t choose(bool condition) {\n"
                "    return condition ? 1 : 0;\n"
                "}\n",
                encoding="utf-8",
            )
            violations = audit_source_tree(source_root)
        self.assertEqual(1, len(violations))
        self.assertIn("ternary operator", violations[0].message)

    def test_checker_reports_each_mechanical_rule(self):
        with tempfile.TemporaryDirectory() as directory:
            source_root = Path(directory) / "SRC"
            domain_root = source_root / "domain"
            domain_root.mkdir(parents=True)
            (source_root / "sample.h").write_text(
                "void sample(void);\n", encoding="utf-8"
            )
            (domain_root / "sample.c").write_text(
                '#include "platform/board.h"\n'
                "void sample(void) {\n"
                "\titems[index++] = malloc(8U);\n"
                "}\n",
                encoding="utf-8",
            )
            violations = audit_source_tree(source_root)
        messages = {violation.message for violation in violations}
        self.assertIn("tab character", messages)
        self.assertIn("embedded increment or decrement", messages)
        self.assertIn("dynamic allocation lacks policy marker", messages)
        self.assertIn("header lacks include guard", messages)
        self.assertIn("domain depends on platform/board.h", messages)

    def test_checker_accepts_documented_allocation_and_standalone_updates(self):
        with tempfile.TemporaryDirectory() as directory:
            source_root = Path(directory) / "SRC"
            source_root.mkdir()
            (source_root / "sample.c").write_text(
                "void sample(void) {\n"
                "    /* CODING_RULES_DYNAMIC_MEMORY: bounded, serialized, freed. */\n"
                "    buffer = malloc(8U);\n"
                "    counter++;\n"
                "    for (size_t index = 0U; index < 2U; index++) {\n"
                "    }\n"
                "}\n",
                encoding="utf-8",
            )
            violations = audit_source_tree(source_root)
        self.assertEqual([], violations)


if __name__ == "__main__":
    unittest.main()
