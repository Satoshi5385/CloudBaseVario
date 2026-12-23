"""Source checks for integration points that still require ESP-IDF."""

from pathlib import Path


APP = Path(__file__).resolve().parents[1] / "SRC" / "app"


def worker_sources(*names: str) -> str:
    return "\n".join((APP / name).read_text(encoding="utf-8") for name in names)


def worker_function(source: str, signature: str) -> str:
    """Use the top-level closing brace so neighboring functions can move."""
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]
