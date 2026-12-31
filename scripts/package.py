import json, zipfile
from pathlib import Path

library = Path("build/android/arm64-v8a/release/libTextPhone.so")
manifest = {"type": "preload-native", "name": "TextPhone", "author": "Dip_playzzz",
            "description": "In-game text messages", "version": "0.1.0",
            "minecraft_versions": ["1.26.71.x"], "entry": library.name}
with zipfile.ZipFile("TextPhone.mcmod", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("manifest.json", json.dumps(manifest, indent=2))
    z.write(library, library.name)
