"""Build the default GIMI component assets from the locked upstream snapshot."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import zlib


ROOT = Path(__file__).resolve().parents[1] / "third_party/gimi-libraries"
TEXT_BACKEND = Path(__file__).resolve().parent / "shaders/gimi_text.hlsl"
TEXT_RENDER = "customshader\\gimiv8\\rendertext"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def document(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def tool(variable, *names):
    override = os.environ.get(variable)
    for name in [override] if override else names:
        if binary := shutil.which(name):
            return binary
    raise ValueError(f"Install {' or '.join(names)}, or point {variable} to the host executable")


def ini_lines(path):
    for raw in path.read_text(encoding="utf-8-sig").splitlines():
        line = raw.strip()
        if line and not line.startswith(";"):
            yield line


def active_inis(root, entrypoints, locked):
    selected = {}

    def include(path):
        path = path.resolve()
        relative = path.relative_to(root).as_posix()
        if relative in selected:
            return
        if relative not in locked or path.suffix.lower() != ".ini":
            raise ValueError(f"Missing locked INI dependency {relative}")
        selected[relative] = path
        use_includes = False
        for line in ini_lines(path):
            if line.startswith("["):
                use_includes = line.lower().startswith("[include")
            elif use_includes:
                key, _, value = line.partition("=")
                if key.strip().lower() == "include":
                    include(path.parent / value.strip().strip('"').replace("\\", "/"))

    for path in entrypoints:
        include(root / path)
    return list(selected.values())


def sections(root, inis):
    for ini in inis:
        namespace = ini.relative_to(root).as_posix().replace("/", "\\").lower()
        name, fields = "", {}
        for line in ini_lines(ini):
            if line.startswith("["):
                if name:
                    yield ini, namespace, name, fields
                name, fields = line[1:].partition("]")[0].strip().lower(), {}
                continue
            key, equals, value = line.partition("=")
            if not equals:
                continue
            key, value = key.strip().lower(), value.strip()
            if name:
                fields.setdefault(key, value)
            elif key == "namespace":
                namespace = value.lower()
        if name:
            yield ini, namespace, name, fields


def qualified(prefix, namespace, section):
    return f"{prefix}\\{namespace}\\{section[len(prefix):]}" if namespace else section


def android_ini(ini):
    source = ini.read_text(encoding="utf-8-sig")
    namespace, section, output = "", "", []
    for line in source.splitlines(keepends=True):
        code = line.strip().lower()
        if code.startswith("["):
            section = code[1:].partition("]")[0]
        key, equals, value = (part.strip() for part in code.partition("="))
        if not section and key == "namespace":
            namespace = value
        if namespace == "gimiv8" and equals:
            if section == "commandlistrendertext" and (key, value) == ("run", "customshaderformattext"):
                continue
            if section == "customshaderrendertext":
                if key in ("depth_clip_enable", "gs-t112"):
                    continue
                if key in ("gs", "topology"):
                    line = "gs = null\n" if key == "gs" else "topology = triangle_list\n"
        output.append(line)
    return "".join(output)


def dependency(root, parent, value, locked):
    name = value.strip('"').replace("\\", "/")
    for base in (parent, root):
        path = (base / name).resolve()
        if path.is_relative_to(root) and path.relative_to(root).as_posix() in locked:
            return path
    raise ValueError(f"Missing locked dependency {value} from {parent.relative_to(root)}")


def shader_dependencies(root, source, locked, visited):
    if source in visited:
        return
    visited.add(source)
    for name in re.findall(r'^\s*#\s*include\s*["<]([^">]+)[">]', source.read_text(encoding="utf-8-sig"), re.M):
        shader_dependencies(root, dependency(root, source.parent, name, locked), locked, visited)


def shaders(root, entries, locked):
    seen = set()
    for ini, namespace, section, fields in entries:
        prefix = next((p for p in ("customshader", "builtincustomshader") if section.startswith(p)), "")
        if not prefix:
            continue
        name = qualified(prefix, namespace, section)
        for stage in ("vs", "ps", "cs", "gs", "hs", "ds"):
            value = fields.get(stage, "null")
            if value.lower() == "null" or (name, stage) in seen:
                continue
            seen.add((name, stage))
            source = dependency(root, ini.parent, value, locked)
            if source.suffix.lower() != ".hlsl":
                raise ValueError(f"Unsupported shader source {source.name} for {name} {stage}")
            includes = set()
            shader_dependencies(root, source, locked, includes)
            includes.remove(source)
            yield name, stage, source, sorted(p.relative_to(root).as_posix() for p in includes)


def inline_data(fields):
    data = fields["data"]
    fmt = fields.get("format", "").lower().removeprefix("dxgi_format_")
    if data.startswith('"') and data.endswith('"'):
        if fmt not in ("", "r8_uint", "r8_sint"):
            raise ValueError(f"Text data cannot use {fmt}")
        return fmt or "r8_uint", data[1:-1].encode("utf-8")
    types = {"r32_float": ("f", float), "r32_uint": ("I", int), "r32_sint": ("i", int),
             "r16_uint": ("H", int), "r8_uint": ("B", int), "r8_sint": ("b", int)}
    values = data.split()
    if values and values[0].lower().removeprefix("dxgi_format_") in types:
        fmt = values.pop(0).lower().removeprefix("dxgi_format_")
    if fmt not in types or not values:
        raise ValueError(f"Unsupported inline resource format {fmt}")
    code, parse = types[fmt]
    numbers = [parse(v) for v in values]
    if any(not math.isfinite(v) for v in numbers):
        raise ValueError("Inline data must be finite")
    return fmt, struct.pack("<" + code * len(numbers), *numbers)


def public_assets(root, pack, entries, locked, inis):
    assets, missing = [], []
    commands = "\n".join(line.lower() for ini in inis for line in ini_lines(ini) if not line.startswith("["))
    for ini, namespace, section, fields in entries:
        if not section.startswith("resource"):
            continue
        name = qualified("resource", namespace, section)
        if "data" in fields and "filename" in fields:
            raise ValueError(f"{name} declares both inline data and a file")
        if "data" in fields:
            fmt, data = inline_data(fields)
            file = f"public-buffers/{len(assets)}.bin"
            target = pack / file
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(data)
            assets.append({"resource": name, "file": file, "kind": "buffer", "format": fmt, "bytes": len(data),
                           "definition": ini.relative_to(root).as_posix(), "inline": True})
        elif "filename" in fields:
            try:
                source = dependency(root, ini.parent, fields["filename"], locked)
            except ValueError:
                aliases = (name, section, "\\" + section[len("resource"):])
                if any(re.search(r"(?<![\w])" + re.escape(alias) + r"(?![\w])", commands) for alias in aliases):
                    raise
                missing.append({"resource": name, "reason": "unreferenced example file absent in upstream"})
                continue
            rel = source.relative_to(root).as_posix()
            kind = "texture" if source.suffix.lower() in {".dds", ".png", ".jpg", ".bmp"} else "buffer"
            assets.append({"resource": name, "file": "sources/" + rel, "kind": kind,
                           "format": fields.get("format", "").lower(), "bytes": source.stat().st_size,
                           "definition": ini.relative_to(root).as_posix()})
    return assets, missing


def package(output):
    lock_path = ROOT / "upstream.json"
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    locked = lock["files"]
    notices = {item["path"]: item["sha256"] for item in lock.get("notices", [])}
    if lock["format"] != 1:
        raise ValueError("Unknown GIMI source snapshot format")
    for path, expected in (locked | notices).items():
        if digest((ROOT / path).read_bytes()) != expected:
            raise ValueError(f"Upstream source checksum changed for {path}")
    inis = active_inis(ROOT, lock["entrypoints"], locked)
    entries = list(sections(ROOT, inis))
    compiler = tool("GIBOX_GLSLANG", "glslang", "glslangValidator")
    validator = tool("GIBOX_SPIRV_VAL", "spirv-val")
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="gibox-libraries-", dir=output) as scratch:
        pack = Path(scratch) / "gimi-libraries"
        pack.mkdir()
        shutil.copyfile(lock_path, pack / "upstream.json")
        for name in locked | notices:
            dest = pack / "sources" / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, dest)
        android_source = pack / "sources/android/gimi_text.hlsl"
        android_source.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(TEXT_BACKEND, android_source)

        includes = []
        for i, ini in enumerate(inis):
            name = f"source-{i}.ini"
            path = ini.relative_to(ROOT).as_posix().replace("/", "\\")
            (pack / name).write_text(android_ini(ini), encoding="utf-8")
            includes.append({"file": name, "path": path})

        modules, shader_sources = [], []
        stages = {"vs": ("vert", "VERTEX_SHADER"), "ps": ("frag", "PIXEL_SHADER"),
                  "cs": ("comp", "COMPUTE_SHADER")}
        for section, stage, source, deps in shaders(ROOT, entries, locked):
            original_source = source.relative_to(ROOT).as_posix()
            android_text = section == TEXT_RENDER and stage in ("vs", "ps")
            if android_text:
                source, deps = TEXT_BACKEND, []
            entry = {"section": section, "stage": stage,
                     "source": original_source, "includes": deps,
                     "status": "spirv" if stage in stages else "source-only"}
            if android_text:
                entry["androidSource"] = android_source.relative_to(pack).as_posix()
            shader_sources.append(entry)
            if stage not in stages:
                continue
            name = f"shaders/{len(modules)}.spv"
            dest = pack / name
            dest.parent.mkdir(exist_ok=True)
            gl_stage, macro = stages[stage]
            bindings = ["--shift-uav-binding", "256", "--shift-ubo-binding", "512",
                        "--shift-sampler-binding", "768"] if stage == "cs" else []
            subprocess.run([compiler, "-D", "-V", "--target-env", "vulkan1.1", "-e", "main",
                            "--auto-map-locations", "--hlsl-iomap", f"-D{macro}=1", "-DSV_Position0=SV_Position", *bindings,
                            *(["--invert-y"] if stage == "vs" else []),
                            f"-I{source.parent}", f"-I{ROOT}", "-S", gl_stage, "-o", str(dest), str(source)], check=True)
            subprocess.run([validator, "--target-env", "vulkan1.1", str(dest)], check=True)
            code = dest.read_bytes()
            if not 20 <= len(code) <= (4 << 20) or len(code) % 4 or code[:4] != b"\x03\x02\x23\x07":
                raise ValueError(f"Invalid SPIR-V for {section} {stage}")
            modules.append({"section": section, "stage": stage, "file": name, "bytes": len(code),
                            "crc32": zlib.crc32(code), **({"positiveViewport": True} if stage == "vs" else {})})
        if not modules:
            raise ValueError("The default public library has no compiled shaders")
        assets, unavailable = public_assets(ROOT, pack, entries, locked, inis)

        # The game loads the same component format it uses for the external Libraries directory.
        identity = hashlib.sha256(b"gibox-public-components-v2\0")
        for entry in sorted(path for path in pack.rglob("*") if path.is_file()):
            identity.update(entry.relative_to(pack).as_posix().encode() + b"\0")
            identity.update(bytes.fromhex(digest(entry.read_bytes())))
        generation = identity.hexdigest()
        document(pack / "texture.json", {
            "format": "gibox-texture-mod", "version": 3, "name": "gimi-libraries", "generation": generation,
            "character": {"id": 10000000}, "variants": {"vars": [], "default": {}}, "textures": [],
            "diag": {"format": "gibox-texture-diag", "version": 1, "name": "gimi-libraries", "ini": "Libraries.ini",
                     "character": 10000000, "rules": [], "resources": [], "variables": []},
            "gpuComponent": 2, "gpuIncludes": includes, "gpuShaderVersion": 1, "gpuShaders": modules,
            "gpuShaderSources": shader_sources,
            "giboxCpuText": 1,
            "gpuPublicAssets": assets, "gpuUnavailableResources": unavailable,
            "librarySignature": generation, "upstream": lock["commit"], "components": lock["components"],
        })
        entries = {}
        for path in sorted(pack.rglob("*")):
            if path.is_file():
                data = path.read_bytes()
                entries[path.relative_to(pack).as_posix()] = {"bytes": len(data), "sha256": digest(data)}
        document(pack / "deploy.json", {"version": 1, "generation": generation, "files": entries})
        dest = output / pack.name
        if dest.exists():
            shutil.rmtree(dest)
        pack.rename(dest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    try:
        package(parser.parse_args().output.resolve())
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"GIMI library packaging failed: {error}\n")
