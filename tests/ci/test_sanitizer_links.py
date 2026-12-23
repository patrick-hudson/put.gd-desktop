"""Every Qt6 executable must carry putgd_build_options so sanitizer builds link its runtime (#3642)."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
CALL_RE = re.compile(r"\b(add_executable|target_link_libraries)\s*\(([^()]*)\)", re.DOTALL)
VISIBILITY = {"PRIVATE", "PUBLIC", "INTERFACE"}


def _strip_comments(text: str) -> str:
    return "\n".join(line.split("#", 1)[0] for line in text.splitlines())


def _parse_cmake_graph(root: Path) -> tuple[set[str], dict[str, set[str]], dict[str, set[str]]]:
    executables: set[str] = set()
    direct_links: dict[str, set[str]] = {}
    propagated_links: dict[str, set[str]] = {}
    files = [root / "CMakeLists.txt", *sorted((root / "cmake").glob("*.cmake"))]
    for path in files:
        text = _strip_comments(path.read_text(encoding="utf-8"))
        for match in CALL_RE.finditer(text):
            kind, raw_args = match.group(1), match.group(2)
            tokens = raw_args.split()
            if not tokens:
                continue
            target = tokens[0]
            if kind == "add_executable":
                executables.add(target)
                direct_links.setdefault(target, set())
                propagated_links.setdefault(target, set())
            else:
                mode = "PUBLIC"
                for tok in tokens[1:]:
                    if tok in VISIBILITY:
                        mode = tok
                        continue
                    direct_links.setdefault(target, set()).add(tok)
                    if mode in ("PUBLIC", "INTERFACE"):
                        propagated_links.setdefault(target, set()).add(tok)
    return executables, direct_links, propagated_links


def _reachable(start: str, direct: dict[str, set[str]], propagated: dict[str, set[str]]) -> set[str]:
    seen: set[str] = set()
    stack = list(direct.get(start, ()))
    while stack:
        cur = stack.pop()
        if cur in seen:
            continue
        seen.add(cur)
        stack.extend(propagated.get(cur, ()))
    return seen


class SanitizerLinks(unittest.TestCase):
    def test_every_qt_executable_links_build_options(self):
        executables, direct, propagated = _parse_cmake_graph(ROOT)
        self.assertIn("putgd-title-window-fixture", executables)
        missing = []
        for exe in sorted(executables):
            deps = _reachable(exe, direct, propagated)
            uses_qt = any(dep.startswith("Qt6::") for dep in deps)
            if uses_qt and "putgd_build_options" not in deps:
                missing.append(exe)
        self.assertEqual(
            missing,
            [],
            f"Qt6 executables missing putgd_build_options (fails to load against ASan-built Qt): {missing}",
        )


if __name__ == "__main__":
    unittest.main()
