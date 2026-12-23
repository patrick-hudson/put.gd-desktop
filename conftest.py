"""pytest reads this before any test file, so no test it runs can reach the desktop (tests/__init__.py)."""
import tests  # noqa: F401
