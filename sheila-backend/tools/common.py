"""Reads the values that `npm run deploy` saved to outputs.json."""
import json
import sys
from pathlib import Path


def outputs():
    path = Path(__file__).resolve().parent.parent / "outputs.json"
    if not path.exists():
        sys.exit("outputs.json not found. Run `npm run deploy` first.")
    return json.loads(path.read_text())["SheilaBackend"]
