"""Package an isolated runtime-only upgrade from a verified, unpacked game."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SRC = Path("emulators/blastem-2b2a182f4522")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_json(path, obj):
    path.write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")


def package(base, tree, out, build, notes):
    # Carry over exactly the files listed by the previous release, never user data.
    previous = json.loads((base/"package.json").read_text())
    old = previous["build"]
    assert build > old and json.loads((base/"data/build.json").read_text())["build"] == old
    stage = out/"Bloodshot"
    stage.mkdir(parents=True, exist_ok=False)
    for entry in previous["files"]:
        name = entry["path"]
        if (not (name.startswith("data/") or name in ("Bloodshot.exe", "Read me.txt"))
                or ".." in name.split("/") or "\\" in name or ":" in name):
            raise ValueError(name)
        if sha(base/name) != entry["sha256"]:
            raise ValueError("Invalid base file " + name)
        (stage/name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(base/name, stage/name)
    shutil.copyfile(tree/"emulators/custom/blastem.exe", stage/"data/runtime/bloodshot-core.exe")
    version = f"0.{build}.0"
    write_json(stage/"data/build.json", dict(schema=1, build=build, version=version))
    readme = stage/"Read me.txt"
    text = readme.read_text(encoding="utf-8").replace(f"build {old}", f"build {build}")
    text = text.replace(f"displays v{old}", f"displays v{build}")
    text = text.replace(f"BUILD {old} -", notes.read_text(encoding="utf-8").strip()+f"\n\nBUILD {old} -", 1)
    readme.write_text(text, encoding="utf-8")

    # Retain the complete upstream archive, headers, libraries and notices.
    # Overlay the exact runtime sources used by build_emulator.py.
    replacements = {}
    for path in (ROOT/"runtime").glob("bloodshot*"):
        assert path.read_bytes() == (tree/SRC/path.name).read_bytes(), path
        replacements[(SRC/path.name).as_posix()] = path.read_bytes()
    options = (tree/SRC/"bloodshot_options.h").read_bytes()
    assert f'"v{build}"'.encode() in options
    replacements[(SRC/"bloodshot_options.h").as_posix()] = options
    license_zip = "data/licenses/runtime-source.zip"
    with zipfile.ZipFile(base/license_zip) as z, zipfile.ZipFile(stage/license_zip, "w", zipfile.ZIP_DEFLATED) as dest:
        for name in z.namelist():
            if name in replacements:
                continue
            content = z.read(name)
            if name == "tools/package_standalone.py":
                script = content.decode("utf-8")
                start = script.index("'''BLOODSHOT")
                end = script.index("''',encoding='utf-8')", start)
                script = script[:start] + "'''" + text + script[end:]
                script = script.replace(f"'build':{old}", f"'build':{build}").replace(f"0.{old}.0",version)
                content = script.encode("utf-8")
            dest.writestr(name,content)
        for name, content in replacements.items():
            dest.writestr(name, content)
    entries = [dict(path=p.relative_to(stage).as_posix(), sha256=sha(p))
               for p in sorted(stage.rglob("*")) if p.is_file()]
    write_json(stage/"package.json", dict(schema=1,build=build,files=entries))
    archive = out/f"Bloodshot-v{build}-Windows.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                z.write(path, path.relative_to(out).as_posix())
    with zipfile.ZipFile(archive) as z:
        assert z.testzip() is None and len(z.namelist()) == len(entries)+1
    write_json(out/"update.json", dict(schema=1, build=build,version=version,
                                       size=archive.stat().st_size,sha256=sha(archive)))
    print(archive, len(entries), "payload files", sha(archive))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("base","tree","out","notes"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--build", required=True, type=int)
    package(**vars(parser.parse_args()))
