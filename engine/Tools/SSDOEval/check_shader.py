# /// script
# requires-python = ">=3.10"
# dependencies = []
# ///
"""Compiles the occluder based SSDO shaders of DeferredShading.cfx standalone with fxc.

The engine only compiles its shaders at run time, and a mistake costs a full engine start to find.
This extracts the section between the 'Occluder based directional occlusion' header and the next
unrelated block, adds stubs for the engine declarations it depends on and compiles every pixel
shader entry point for the relevant runtime flag permutations.

It does not run the CryFX parser of the engine. A few constructs that parser is known to reject are
checked for separately, anything else it rejects only shows up in the engine log.

Usage: uv run Tools/SSDOEval/check_shader.py
"""

import glob
import itertools
import os
import re
import subprocess
import sys
import tempfile

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SHADER = os.path.join(REPO, 'Engine', 'Shaders', 'HWScripts', 'CryFX', 'DeferredShading.cfx')

STUBS = """
#define half float
#define half2 float2
#define half3 float3
#define half4 float4
struct vtxOut { float4 WPos : SV_Position; float4 baseTC : TEXCOORD0; };
struct pixout { float4 Color : SV_Target0; };
float4x4 CV_ViewMatr;
float4x4 CV_InvViewMatr;
float3 DecodeGBufferNormal(float4 bufferA) { return normalize(bufferA.xyz * 2 - 1); }
float3x4 CV_ScreenToWorldBasis;
float4x4 CV_PrevViewProjMatr;
float4 CV_NearFarClipDist;
float2 DecodeMotionVector(float2 encoded) { encoded = (encoded - 127.0 / 255.0) * 2.0; return encoded * abs(encoded); }
"""

# entry point -> runtime flags that change its code
ENTRY_POINTS = {
    'CORTAO_Prepass_PS': [],
    'CORTAO_PrepassMip_PS': [],
    'CORTAO_Sampling_PS': ['SAMPLE0', 'SAMPLE1', 'SAMPLE2', 'SAMPLE3'],
    'CORTDO_Sampling_PS': ['SAMPLE0', 'SAMPLE1', 'SAMPLE2', 'SAMPLE3', 'SAMPLE4', 'SAMPLE5'],
    'CORTAO_Filter_PS': [],
    'CORTAO_Temporal_PS': [],
    'SSDORef_Sampling_PS': [],
    'SSDORef_Resolve_PS': [],
    'SSDO_DebugView_PS': [],
}

# Combinations the engine never requests
def is_valid(flags):
    if 'SAMPLE3' in flags and ('SAMPLE0' in flags or 'SAMPLE1' in flags):
        return False  # 32 samples is quality 4 = SAMPLE3 only
    if 'SAMPLE4' in flags and 'SAMPLE5' in flags:
        return False  # ray count index 3 doesn't exist
    return True


def find_fxc():
    candidates = glob.glob(r'C:\Program Files (x86)\Windows Kits\10\bin\*\x64\fxc.exe')
    if not candidates:
        sys.exit('fxc.exe not found in the Windows 10 SDK')
    return sorted(candidates)[-1]


def extract_section():
    text = open(SHADER, encoding='utf-8').read().replace('\r\n', '\n')
    start = text.index('// Occluder based directional occlusion')
    end = text.index('technique SSDO_DebugView', start)
    section = text[start:end]

    # Techniques are CryFX syntax
    section = re.sub(r'^technique \w+\n\{.*?^\}\n', '', section, flags=re.S | re.M)
    return re.sub(r'%_RT_(\w+)', r'RT_\1', section)


def lint_cryfx(section):
    """Constructs fxc accepts but the CryFX parser of the engine does not (each one found the hard way)."""
    problems = []
    for number, line in enumerate(section.splitlines(), 1):
        stripped = line.strip()
        if re.match(r'#\s*define\s+\w+\(', stripped):
            problems.append((number, 'function-like macro', stripped))
        if stripped.startswith('#define') and '//' in stripped:
            problems.append((number, 'trailing comment on a #define line (crashes the engine at startup)', stripped))
        if re.match(r'#\s*(if|elif)', stripped) and re.search(r'==|!=|<|>|defined', stripped):
            problems.append((number, '#if with a comparison (only plain flags and names are evaluated)', stripped))
        if re.match(r'#\s*elif', stripped):
            problems.append((number, '#elif (use nested #if / #else)', stripped))
    return problems


def main():
    fxc = find_fxc()
    section = extract_section()
    source = STUBS + section

    problems = lint_cryfx(section)
    for number, reason, text in problems:
        print('CryFX: section line %d: %s' % (number, reason))
        print('   ' + text)
    if problems:
        sys.exit(1)

    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, 'occluder_section.hlsl')
        open(path, 'w', encoding='utf-8').write(source)

        failures = 0
        compiled = 0
        for entry, flags in ENTRY_POINTS.items():
            for values in itertools.product([0, 1], repeat=len(flags)):
                enabled = [f for f, v in zip(flags, values) if v]
                if not is_valid(enabled):
                    continue

                defines = ['/DRT_%s=%d' % (f, v) for f, v in zip(flags, values)]
                # Flags an entry point doesn't depend on still have to be defined
                defines += ['/DRT_%s=0' % f for f in ('SAMPLE0', 'SAMPLE1', 'SAMPLE2', 'SAMPLE3', 'SAMPLE4', 'SAMPLE5') if f not in flags]

                result = subprocess.run([fxc, '/nologo', '/T', 'ps_5_0', '/E', entry, '/Fo', os.path.join(tmp, 'out.bin')] + defines + [path],
                                        capture_output=True, text=True)
                compiled += 1
                messages = [l for l in (result.stdout + result.stderr).splitlines() if 'error' in l or 'warning' in l]
                if result.returncode != 0 or messages:
                    failures += result.returncode != 0
                    print('%s [%s]' % (entry, ' '.join(enabled) or '-'))
                    for line in messages[:8]:
                        print('   ' + line.replace(path, 'section'))

        print('%d permutations compiled, %d failed' % (compiled, failures))
        sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
