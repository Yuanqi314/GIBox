"""Run Vulkan interception protocol and SPIR-V validation tests on the host."""
import argparse
import os
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--include", action="append", type=Path, default=[],
                        help="Additional header directory, repeatable")
    parser.add_argument("--reflect", required=True, type=Path, help="SPIRV-Reflect object or library")
    parser.add_argument("--spirv-tools", required=True, type=Path, help="SPIRV-Tools library")
    parser.add_argument("--library-pack", type=Path, help="Built GIMI library package to test")
    parser.add_argument("--out", type=Path, help="Output directory, defaults to build/host")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    out = args.out.resolve() if args.out else root / "build" / "host"
    out.mkdir(parents=True, exist_ok=True)
    binary = out / "vk_protocol_test"
    headers = [*args.include, root / "app/src/main/cpp", root / "third_party/bcdec", root / "third_party/dobby-api"]
    command = [
        args.cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror",
        "-DGIBOX_HOST_TEST", "-DGIBOX_VK_TINT_TEST", "-DGIBOX_VK_SPIRV_VALIDATION",
        *(f"-I{folder.resolve()}" for folder in headers),
        "tests/vk_hook_test.cpp", "app/src/main/cpp/dds.cpp",
        str(args.reflect.resolve()), str(args.spirv_tools.resolve()), "-pthread", "-o", str(binary),
    ]
    subprocess.run(command, cwd=root, check=True)
    env = os.environ.copy()
    if args.library_pack:
        env["GIBOX_TEST_LIBRARY_PACK"] = str(args.library_pack.resolve())
    subprocess.run([str(binary)], cwd=root, env=env, check=True)
    print("Vulkan protocol and SPIR-V validation passed on the host. GPU and game tests are separate.")


if __name__ == "__main__":
    main()
