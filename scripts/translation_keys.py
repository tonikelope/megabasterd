"""Generate just the application keys for validating partial external Qt catalogs."""
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

catalog, output = map(Path, sys.argv[1:])
keys = sorted((context.findtext("name"), entry.findtext("source"))
              for context in ET.parse(catalog).iter("context") for entry in context.iter("message"))
output.write_text("".join("{" + json.dumps(context) + ", " + json.dumps(text) + "},\n"
                          for context, text in keys), encoding="utf-8")
