"""Generate the embedded Vulkan transfer kernel. Requires glslang and spirv-val."""
import os
import struct
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1] / 'app/src/main/cpp'
for shader in ('vk_gate', 'vk_gate_image'):
    with tempfile.TemporaryDirectory() as tmp:
        output = Path(tmp) / 'gate.spv'
        subprocess.run([os.getenv('GLSLANG', 'glslangValidator'), '-V', '--target-env', 'vulkan1.1',
                        '-g0', str(root / f'{shader}.comp'), '-o', str(output)], check=True)
        subprocess.run([os.getenv('SPIRV_VAL', 'spirv-val'), '--target-env', 'vulkan1.1', str(output)], check=True)
        words = ['0x%08x' % w for w, in struct.iter_unpack('<I', output.read_bytes())]
        (root / f'{shader}.inc').write_text(f'// Generated from {shader}.comp by tools/compile_gate.py\n' +
                                         ''.join(','.join(words[i:i+8]) + ',\n' for i in range(0, len(words), 8)))
