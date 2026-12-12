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
    parser.add_argument("--gpu-loader", type=Path, help="Also run the offscreen branch test with this Vulkan loader")
    parser.add_argument("--out", type=Path, help="Output directory, defaults to build/host")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    out = args.out.resolve() if args.out else root / "build" / "host"
    out.mkdir(parents=True, exist_ok=True)
    binary = out / "vk_protocol_test"
    headers = [*args.include, root / "app/src/main/cpp", root / "third_party/bcdec", root / "third_party/dobby-api"]
    common = [
        args.cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror",
        "-DGIBOX_HOST_TEST", "-DGIBOX_VK_TINT_TEST", "-DGIBOX_VK_SPIRV_VALIDATION",
        *(f"-I{folder.resolve()}" for folder in headers),
    ]
    def build(source, target, *extra):
        command = [*common, source, "app/src/main/cpp/dds.cpp", str(args.reflect.resolve()),
                   str(args.spirv_tools.resolve()), "-pthread", *extra, "-o", str(target)]
        subprocess.run(command, cwd=root, check=True)

    build("tests/vk_hook_test.cpp", binary)
    env = os.environ.copy()
    if args.library_pack:
        env["GIBOX_TEST_LIBRARY_PACK"] = str(args.library_pack.resolve())
    subprocess.run([str(binary)], cwd=root, env=env, check=True)
    print("Vulkan protocol and SPIR-V validation passed on the host. GPU and game tests are separate.")
    if args.gpu_loader:
        gpu = out / "vk_branch_test"
        build("tests/vk_branch_test.cpp", gpu, str(args.gpu_loader.resolve()), "-ldl")
        result = subprocess.run([str(gpu)], cwd=root, env=env)
        if result.returncode == 77:
            print("Offscreen Vulkan test skipped. No usable device or Vulkan instance.")
        else:
            result.check_returncode()


if __name__ == "__main__":
    main()
