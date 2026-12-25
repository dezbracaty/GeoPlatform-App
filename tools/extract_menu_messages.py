#!/usr/bin/env python3
"""Declare translatable menu JSON text for the existing gettext extractor."""

import json
from pathlib import Path
import sys


def menu_messages(items):
    for item in items:
        if item.get("translate"):
            yield item["text"]
        yield from menu_messages(item.get("items", []))


def main():
    source, output = map(Path, sys.argv[1:])
    configuration = json.loads(source.read_text(encoding="utf-8"))
    messages = dict.fromkeys(
        message
        for environment in configuration["environments"].values()
        for group in environment["groups"].values()
        for message in menu_messages(group["items"])
    )
    output.write_text(
        "".join(f"_TN({json.dumps(message, ensure_ascii=False)});\n" for message in messages),
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
