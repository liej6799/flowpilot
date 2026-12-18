"""Resolve Legacypilot's package imports against the project or app root."""

from pathlib import Path

__path__.append(str(Path(__file__).resolve().parents[1]))
