"""Argument types for explicit tool inputs. Path("") otherwise selects the current directory."""

import argparse
from pathlib import Path


def nonblank(value):
    if not value.strip():
        raise argparse.ArgumentTypeError("expected a nonblank value")
    return value


def nonblank_path(value):
    return Path(nonblank(value))
