"""Run Vulkan interception protocol and SPIR-V validation tests on the host."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--include", action="append", type=Path, default=[],
                        help="Additional header directory, repeatable")
    parser.add_argument("--reflect", required=True, type=Path, help="SPIRV-Reflect object or library")
    parser.add_argument("--spirv-tools", required=True, type=Path, help="SPIRV-Tools library")
    parser.add_argument("--library-pack", type=Path, help="Built GIMI library package to test")
    parser.add_argument("--gpu-loader", type=Path, help="Also run the offscreen branch test with this Vulkan loader")
    parser.add_argument("--skin-capture", type=Path,
                        help="Optional captured shader, rest, weights, palette-current and palette-previous .bin directory")
    parser.add_argument("--gpu-wrapper", type=Path,
                        help="Optional launcher for device-side validation layers, applied only to Vulkan tests")
    parser.add_argument("--public-gpu", action="store_true",
                        help="Compile disposable public shader fixtures and run the complete offscreen draw/submit/Present tests")
    parser.add_argument("--public-benchmark", action="store_true",
                        help="Also time the same 32-draw offscreen pass with observers off, on and with diagnostic capture")
    parser.add_argument("--buffer-spv", nargs=3, type=Path, metavar=("CS","VS","PS"),
                        help="Run tests/vk_buffer_test.cpp with the three compiled fixture stages and --gpu-loader")
    parser.add_argument("--out", type=Path, help="Output directory, defaults to build/host")
    args = parser.parse_args()
    if args.public_benchmark:
        args.public_gpu = True
    if args.public_gpu and not (args.gpu_loader and args.library_pack):
        parser.error("--public-gpu requires --gpu-loader and --library-pack")
    if args.buffer_spv and not args.gpu_loader:
        parser.error("--buffer-spv requires --gpu-loader")
    if args.gpu_wrapper and not args.gpu_loader:
        parser.error("--gpu-wrapper requires --gpu-loader")
    if args.skin_capture:
        if not args.gpu_loader:
            parser.error("--skin-capture requires --gpu-loader")
        for name in ("shader", "rest", "weights", "palette-current", "palette-previous"):
            if not (args.skin_capture / (name + ".bin")).is_file():
                parser.error(f"Missing skin capture file {name}.bin")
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
    def run_gpu(*command, skip_missing=False, **extra_env):
        # A validation layer can report a synchronization failure even if
        # vkQueueSubmit succeeds and the expected pixels happen to be read.
        prefix = [str(args.gpu_wrapper.resolve())] if args.gpu_wrapper else []
        result = subprocess.run([*prefix, *command], cwd=root, env=dict(env, **extra_env),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        print(result.stdout, end="", flush=True)
        if any(tag in result.stdout for tag in ("SYNC-HAZARD-", "Validation Error:", "VUID-")):
            raise RuntimeError(f"Vulkan validation failure in {command[0]}")
        if skip_missing and result.returncode == 77:
            return False
        result.check_returncode()
        return True

    subprocess.run([str(binary)], cwd=root, env=env, check=True)
    print("Vulkan protocol and SPIR-V validation passed on the host. GPU and game tests are separate.")
    if args.gpu_loader:
        gpu = out / "vk_branch_test"
        build("tests/vk_branch_test.cpp", gpu, str(args.gpu_loader.resolve()), "-ldl")
        skin_env = {"GIBOX_TEST_SKIN_CAPTURE": str(args.skin_capture.resolve())} if args.skin_capture else {}
        if not run_gpu(str(gpu), skip_missing=True, **skin_env):
            print("Offscreen Vulkan test skipped. No usable device or Vulkan instance.")
        else:
            if args.public_gpu:
                from public_vulkan_fixture import prepare, validate_driver_variants
                public = out / "vk_public_test"
                flags = ["-O2"] if args.public_benchmark else []
                build("tests/vk_public_test.cpp", public, str(args.gpu_loader.resolve()), "-ldl", *flags)
                with tempfile.TemporaryDirectory(prefix="gibox-offscreen-") as folder:
                    expected = prepare(args.library_pack.resolve(), Path(folder))
                    modules = Path(folder) / "driver"
                    modules.mkdir()
                    run_gpu(str(public), folder, GIBOX_TEST_MODULES=str(modules))
                    validate_driver_variants(Path(folder), expected)
                    if args.public_benchmark:
                        for mode in ("off", "on", "trace"):
                            run_gpu(str(public), folder, mode)
            if args.buffer_spv:
                trial = out / "vk_buffer_test"
                subprocess.run([*common, "tests/vk_buffer_test.cpp", str(args.gpu_loader.resolve()), "-o", str(trial)],
                               cwd=root, check=True)
                run_gpu(str(trial), *(str(f.resolve()) for f in args.buffer_spv))


if __name__ == "__main__":
    main()
