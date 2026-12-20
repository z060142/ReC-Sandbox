# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy", "pillow"]
# ///
"""Measurement harness for the SSDO methods (r_ssdoMethod 0-3).

Runs the GameLauncher of a prebuilt engine on a small fixed test level, captures the directional
occlusion buffer through r_ssdoDebug and compares the methods against the geometric truth: the test
level only consists of the flat terrain and boxes of known size, so the occlusion of every pixel can
be ray traced offline from its world position (captured from the engine).

    uv run Tools/SSDOEval/ssdo_eval.py setup   --engine <engine dir>
    uv run Tools/SSDOEval/ssdo_eval.py deploy  --engine <engine dir>
    uv run Tools/SSDOEval/ssdo_eval.py run     --engine <engine dir> --name ctdo r_ssdoMethod=2
    uv run Tools/SSDOEval/ssdo_eval.py suite   --engine <engine dir>     (static camera)
    uv run Tools/SSDOEval/ssdo_eval.py sweep   --engine <engine dir>     (static camera, parameters one at a time)
    uv run Tools/SSDOEval/ssdo_eval.py motion  --engine <engine dir>     (moving camera and flicker)

The engine directory is a binary engine installation (bin/win_x64/GameLauncher.exe, engine/*.pak,
Templates/). 'deploy' copies the renderer DLLs built in this repository and the modified shader into it.
"""

import argparse
import glob
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import uuid
import zipfile

import numpy as np
from PIL import Image

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
DEFAULT_OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'out')
PROJECT_NAME = '_ssdo_eval'

WIDTH, HEIGHT = 1280, 720

# World space radius of the occlusion. The methods additionally limit the radius on screen, which is raised to its
# maximum here so that the limit never applies in the test view and the truth can use the same radius everywhere.
RADIUS = 1.0

# Applied to every run. Temporal AA is off: it jitters the projection, which restarts the reference accumulation,
# and the measurements are about what the methods do on their own.
BASE_CVARS = {
    'r_fullscreen': 0,
    'r_width': WIDTH,
    'r_height': HEIGHT,
    'r_ShadersAllowCompilation': 1,
    'r_ShadersAsyncCompiling': 0,
    'r_ShadersRemoteCompiler': 0,
    'sys_crashrpt': 0,
    'r_DisplayInfo': 0,
    'r_AntialiasingMode': 0,
    'r_ssdo': 1,
    'r_ssdoDebug': 1,
    'r_ssdoCTRadius': RADIUS,
    'r_ssdoCTMaxScreenRadius': 0.5,
    # The values the numbers in the design document were measured with. They were the defaults until 2026-12-02
    # (see defaults_measured.cfg), the cases override them where they vary them.
    'r_ssdoCTDetail': 3,
    'r_ssdoCTPattern': 0,
    'r_ssdoCTTemporalFrames': 16,
    # Gets merged into the output of every method except the reference
    'r_HeightMapAO': 0,
}

# ---------------------------------------------------------------------------------------------------------------------
# Test level

# The terrain of the Blank template level is flat at this height
GROUND = 32.0

# A cube with an edge length of 1, centered at its origin
CUBE = '%ENGINE%/EngineAssets/Objects/primitive_cube.cgf'
MATERIAL = 'objects/helper_illum.mtl'

# Boxes as (center x, center y, height of the center above the ground, size x, size y, size z)
SCENE = [
    # Wall meeting the floor
    (510.0, 523.0, 1.5, 6.0, 6.0, 6.0),
    # Cubes resting on the floor, two of them forming a crevice
    (511.4, 518.2, 0.5, 1.0, 1.0, 1.0),
    (512.3, 517.4, 0.25, 0.5, 0.5, 0.5),
    (513.6, 516.4, 0.8, 1.6, 1.6, 1.6),
    # Two stacked cubes
    (508.6, 517.6, 0.45, 0.9, 0.9, 0.9),
    (508.6, 517.6, 1.15, 0.5, 0.5, 0.5),
    # Thin geometry: a slab floating above the floor, a pillar and an upright plate.
    # This is where the unknown thickness of the surfaces in the depth buffer matters.
    (510.4, 516.0, 0.5, 1.0, 1.0, 0.25),
    (509.7, 516.9, 0.8, 0.2, 0.2, 1.6),
    (507.2, 517.0, 0.5, 0.1, 1.5, 1.0),
]

# Camera poses as (x, y, z, pitch, roll, yaw) in degrees, the argument order of e_CameraGoto.
# Every run places the camera with e_CameraGoto, so that all captures share exactly the same view.
CAMERA = (510.2, 512.8, GROUND + 2.3, -22.0, 0.0, 0.0)

# The moving camera test travels along a straight line from here to CAMERA, while turning
MOTION_START = (508.4, 512.2, GROUND + 2.6, -26.0, 0.0, -14.0)

ENTITY_TEMPLATE = '''  <Entity Name="{name}" Pos="{x},{y},{z}" Scale="{sx},{sy},{sz}" EntityClass="Entity" EntityId="{eid}" EntityGuid="{guid1}" Layer="Main">
   <Properties />
   <Components>
    <Component CryXmlVersion="2" TypeGUID="6ddd0033-6aaa-4b71-b8ea-108258205e29" TypeName="Cry::DefaultComponents::CStaticMeshComponent" GUID="{guid2}" Name="" UserAdded="true">
     <Transform>
      <translation>
       <position>
        <element element="0"/>
        <element element="0"/>
        <element element="0"/>
       </position>
      </translation>
      <rotation x="0" y="-0" z="0"/>
      <scale>
       <element element="1"/>
       <element element="1"/>
       <element element="1"/>
      </scale>
     </Transform>
     <properties Type="RenderAndCollider" FilePath="{mesh}" Material="{material}">
      <IEditorEntityComponent />
      <Render ShadowSpec="Low" IgnoreVisArea="false" IgnoreTerrainLayerBlend="false" IgnoreDecalBlend="false" ViewDistRatio="100" LODDistance="100" GIMode="None"/>
      <Physics WeightType="EWeightType::Mass" Density="0" Mass="10"/>
     </properties>
    </Component>
   </Components>
  </Entity>
'''


def scene_boxes():
    """Minimum and maximum corners of all boxes, shape (boxes, 3) each."""
    boxes = np.array(SCENE, dtype=np.float64)
    center = boxes[:, 0:3] + np.array([0.0, 0.0, GROUND])
    half = boxes[:, 3:6] * 0.5
    return center - half, center + half


def project_dir(engine):
    return os.path.join(engine, PROJECT_NAME)


def build_mission_xml(original):
    """Adds the test objects to the mission file of the template level and moves the spawn point next to the camera."""
    text = original.decode('utf-8')

    entities = ''
    for i, (x, y, height, sx, sy, sz) in enumerate(SCENE):
        entities += ENTITY_TEMPLATE.format(name='SsdoEval%d' % i, x=x, y=y, z=GROUND + height, sx=sx, sy=sy, sz=sz, eid=100 + i,
                                           guid1=uuid.uuid5(uuid.NAMESPACE_OID, 'ssdo-eval-entity-%d' % i),
                                           guid2=uuid.uuid5(uuid.NAMESPACE_OID, 'ssdo-eval-component-%d' % i),
                                           mesh=CUBE, material=MATERIAL)

    assert text.count(' </Objects>') == 1
    text = text.replace(' </Objects>', entities + ' </Objects>')

    # Let the level provide a height map AO frustum, so r_HeightMapAO can be tested (the suite keeps the cvar off)
    assert text.count('HeightMapAO="0"') == 1
    text = text.replace('HeightMapAO="0"', 'HeightMapAO="1"')

    # e_CameraGoto only overrides the camera in place when the player is within 10 m of the requested position
    spawn_old = '<Entity Name="SpawnPoint" Pos="510,516,34"'
    spawn_new = '<Entity Name="SpawnPoint" Pos="%g,%g,%g"' % CAMERA[0:3]
    assert text.count(spawn_old) == 1
    return text.replace(spawn_old, spawn_new).encode('utf-8')


def cmd_setup(args):
    engine = args.engine
    template = os.path.join(engine, 'Templates', 'schematyc', 'Blank')
    project = project_dir(engine)

    if os.path.isdir(project):
        shutil.rmtree(project)
    shutil.copytree(template, project)

    # The material used for the boxes only ships with the C++ template
    objects_src = os.path.join(engine, 'Templates', 'cpp', 'Blank', 'Assets', 'objects')
    shutil.copytree(objects_src, os.path.join(project, 'Assets', 'objects'), dirs_exist_ok=True)

    # level.pak is a zip archive, rewrite it with the patched mission file
    level_src = os.path.join(template, 'Assets', 'levels', 'example', 'level.pak')
    level_dst = os.path.join(project, 'Assets', 'levels', 'example', 'level.pak')
    with zipfile.ZipFile(level_src) as zin, zipfile.ZipFile(level_dst, 'w', zipfile.ZIP_DEFLATED) as zout:
        for item in zin.infolist():
            data = zin.read(item.filename)
            if item.filename.lower() == 'mission_mission0.xml':
                data = build_mission_xml(data)
            info = zipfile.ZipInfo(item.filename, item.date_time)
            info.compress_type = item.compress_type
            info.external_attr = item.external_attr
            zout.writestr(info, data)

    print('test project created at', project)


# ---------------------------------------------------------------------------------------------------------------------
# Running the engine

def engine_processes(engine):
    """Processes started from the engine directory (they lock the DLLs and would overlap captures)."""
    script = "Get-Process | Where-Object { $_.Path -like '%s*' } | ForEach-Object { '{0} {1}' -f $_.Id, $_.Name }" % engine.replace("'", "''")
    result = subprocess.run(['powershell', '-NoProfile', '-Command', script], capture_output=True, text=True)
    return [line.split(' ', 1) for line in result.stdout.splitlines() if line.strip()]


def require_idle_engine(engine):
    running = engine_processes(engine)
    if running:
        sys.exit('The engine is in use, close it first: ' + ', '.join('%s (pid %s)' % (name, pid) for pid, name in running))


def cmd_deploy(args):
    engine = args.engine
    require_idle_engine(engine)

    # Cry3DEngine is needed for Light Propagation Volumes (it collects the casters of their reflective shadow maps)
    bin_dst = os.path.join(engine, 'bin', 'win_x64')
    for name in ('Cry3DEngine', 'CryRenderD3D11', 'CryRenderD3D12', 'CryRenderVulkan'):
        for ext in ('.dll', '.pdb'):
            src = os.path.join(REPO, 'bin', 'win_x64', name + ext)
            dst = os.path.join(bin_dst, name + ext)
            if os.path.isfile(src):
                # Keep the binary the engine shipped with
                if ext == '.dll' and os.path.isfile(dst) and not os.path.isfile(dst + '.orig'):
                    shutil.copy2(dst, dst + '.orig')
                shutil.copy2(src, dst)
                print('deployed', name + ext)

    shader_dst = os.path.join(engine, 'engine', 'Shaders', 'HWScripts', 'CryFX')
    os.makedirs(shader_dst, exist_ok=True)
    # LPV.cfi only exists on branches with light propagation volumes, Total_Illumination.cfx and CommonSVO.cfi are the voxel GI,
    # CommonShadowGenPass.cfi draws the wide depth views (r_ssdoCTWideDepth)
    for name in ('DeferredShading.cfx', 'TiledShading.cfi', 'LPV.cfi', 'Total_Illumination.cfx', 'CommonSVO.cfi', 'CommonShadowGenPass.cfi'):
        src = os.path.join(REPO, 'Engine', 'Shaders', 'HWScripts', 'CryFX', name)
        if os.path.isfile(src):
            shutil.copy2(src, shader_dst)
            print('deployed', name)

    # The list of runtime flags per shader type. Without it a flag a shader newly uses is masked out without any
    # message (light propagation volumes select their branch of tiled shading with %_RT_SAMPLE6).
    shutil.copy2(os.path.join(REPO, 'Engine', 'Shaders', 'RunTime.ext'), os.path.join(engine, 'engine', 'Shaders'))
    print('deployed RunTime.ext')


def parse_cvars(pairs):
    cvars = {}
    for pair in pairs:
        key, _, value = pair.partition('=')
        if not value:
            sys.exit('expected cvar=value, got ' + pair)
        cvars[key] = value
    return cvars


def goto(pose):
    return 'e_CameraGoto %.4f %.4f %.4f %.3f %.3f %.3f' % tuple(pose)


def launch(engine, label, cvars, script_lines, timeout=300):
    """Starts the launcher with a script of console commands, which has to end with 'quit'.

    wait_seconds and wait_frames block the commands following them, everything in between runs in one frame.
    """
    require_idle_engine(engine)

    project = project_dir(engine)
    if not os.path.isdir(project):
        sys.exit("test project missing, run 'setup' first")

    # The 'exec' command of the engine writes one byte past the buffer it reads the file into (file size + 1 bytes).
    # That only corrupts the heap, and kills the launcher while executing the file, when the buffer exactly fills its
    # allocation (seen with buffers of 176 and 2984 bytes, both multiples of 8), so the script is padded to a length
    # that leaves room.
    text = '\n'.join(script_lines) + '\n'
    while (len(text) + 1) % 8 != 4:
        text += ' '
    open(os.path.join(project, 'ssdo_eval_run.cfg'), 'w', newline='\n').write(text)

    all_cvars = dict(BASE_CVARS)
    all_cvars.update(cvars)

    command = [os.path.join(engine, 'bin', 'win_x64', 'GameLauncher.exe'), '-project', os.path.join(project, 'Game.cryproject')]
    for key, value in all_cvars.items():
        command += ['+' + key, str(value)]
    # Without sys_NoMouse the launcher confines the mouse to its window whenever it has the focus, which gets in the
    # way of whoever works on the machine while a measurement runs. The mouse is set up before the command line is
    # read, so the variable has to come from the project file.
    project_file = os.path.join(project, 'Game.cryproject')
    settings = json.load(open(project_file, encoding='utf-8'))
    if settings.setdefault('console_variables', {}).get('sys_NoMouse') != '1':
        settings['console_variables']['sys_NoMouse'] = '1'
        json.dump(settings, open(project_file, 'w', encoding='utf-8'), indent='\t')

    command += ['+exec', 'ssdo_eval_run.cfg']

    process = subprocess.Popen(command, cwd=os.path.join(engine, 'bin', 'win_x64'))
    try:
        process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        print('  %s: timed out after %ds, killed' % (label, timeout))

    # Give the files of this instance time to be released before the next one starts
    time.sleep(2)


ATTEMPTS = 3


def capture_dirs(engine):
    """The launcher writes to 'user', or to 'user(2)' and so on when it believes another instance is running.
    That happens when it is started right after the previous one quit, which a pause in launch() mostly avoids."""
    return glob.glob(os.path.join(glob.escape(project_dir(engine)), 'user*', 'ssdo_eval'))


def read_capture(path):
    return np.asarray(Image.open(path).convert('RGB'))


def run_case(engine, name, cvars, out_dir, settle_frames=30, load_seconds=12, camera=None):
    """Captures one frame of a static camera without loss. Returns the PNG path."""
    if camera is None:
        camera = CAMERA  # Looked up now: other scripts replace it
    def find_captures():
        return [f for f in (os.path.join(d, 'capture.tga') for d in capture_dirs(engine)) if os.path.isfile(f)]

    # The render thread writes the capture a few frames after the command. The script waits a second before quitting
    # for that reason; should a capture still be missing, the run is repeated.
    for attempt in range(ATTEMPTS):
        for stale in find_captures():
            os.remove(stale)

        launch(engine, name, cvars, [
            'wait_seconds %d' % load_seconds,
            goto(camera),
            'wait_frames %d' % settle_frames,
            'capture_file_format tga',
            'capture_file_name %USER%/ssdo_eval/capture.tga',
            'capture_frame_once 1',
            'capture_frames 1',
            'wait_seconds 1',
            'quit'])

        if find_captures():
            break
        print('  %s: no capture was written (attempt %d of %d)' % (name, attempt + 1, ATTEMPTS))

    if not find_captures():
        sys.exit('%s: no capture was written, see %s' % (name, os.path.join(engine, 'game.log')))

    os.makedirs(out_dir, exist_ok=True)
    png = os.path.join(out_dir, name + '.png')
    Image.fromarray(read_capture(find_captures()[0])).save(png)
    return png


def run_sequence(engine, name, cvars, poses, frames_before, frames_after, settle_frames=30, load_seconds=12):
    """Moves the camera through the given poses, one per frame, and captures consecutive frames around the last one.

    The capture starts frames_before poses ahead of the last pose and continues for frames_after frames with the camera
    resting there. Returns the frames as a list of arrays.
    """
    lines = ['wait_seconds %d' % load_seconds, goto(poses[0]), 'wait_frames %d' % settle_frames]
    for i, pose in enumerate(poses):
        if i == len(poses) - 1 - frames_before:
            lines += ['capture_file_format tga', 'capture_folder %USER%/ssdo_eval/sequence', 'capture_frames 1']
        lines += [goto(pose), 'wait_frames 1']
    lines += ['wait_frames %d' % frames_after, 'capture_frames 0', 'wait_seconds 1', 'quit']

    for attempt in range(ATTEMPTS):
        for d in capture_dirs(engine):
            shutil.rmtree(os.path.join(d, 'sequence'), ignore_errors=True)
        launch(engine, name, cvars, lines)

        files = sorted(f for d in capture_dirs(engine) for f in glob.glob(os.path.join(glob.escape(d), 'sequence', '*.tga')))
        if files:
            break
        print('  %s: no frames were captured (attempt %d of %d)' % (name, attempt + 1, ATTEMPTS))

    if not files:
        sys.exit('%s: no frames were captured, see %s' % (name, os.path.join(engine, 'game.log')))
    return [read_capture(f) for f in files]


def cmd_run(args):
    png = run_case(args.engine, args.name, parse_cvars(args.cvars), args.out, args.settle_frames)
    print(png)


# ---------------------------------------------------------------------------------------------------------------------
# Geometric truth

def capture_geometry(engine, out_dir):
    """World position and normal of every pixel, taken from the debug view of the engine.

    r_ssdoDebug 3/4/5 output the high, middle and low byte of the position as a 24 bit fixed point number
    with a range of 4096 m, r_ssdoDebug 6 the normal of the GBuffer.
    """
    position = np.zeros((HEIGHT, WIDTH, 3))
    for mode, weight in ((3, 65536.0), (4, 256.0), (5, 1.0)):
        png = run_case(engine, 'geometry_position%d' % mode, {'r_ssdoDebug': mode}, out_dir, 10)
        position += np.asarray(Image.open(png), dtype=np.float64) * weight
    position *= 4096.0 / 2.0 ** 24

    png = run_case(engine, 'geometry_normal', {'r_ssdoDebug': 6}, out_dir, 10)
    normal = np.asarray(Image.open(png), dtype=np.float64) / 255.0 * 2.0 - 1.0

    valid = position.sum(axis=2) > 0.0  # The sky is written as zero
    return position, normal, valid


def distance_to_scene(points):
    """Signed distance of points (n, 3) to the union of the ground and the boxes, and to the boxes alone."""
    box_min, box_max = scene_boxes()
    center = (box_min + box_max) * 0.5
    half = (box_max - box_min) * 0.5

    q = np.abs(points[:, None, :] - center[None]) - half[None]
    outside = np.linalg.norm(np.maximum(q, 0.0), axis=2)
    inside = np.minimum(q.max(axis=2), 0.0)
    boxes = (outside + inside).min(axis=1)

    return np.minimum(points[:, 2] - GROUND, boxes), boxes


def trace_visibility(origins, axis, sign, rng, ray_count_sqrt=32, chunk=2048):
    """Cosine weighted fraction of the hemisphere that is free of geometry within RADIUS, per origin.

    origins: (n, 3), axis / sign: the axis aligned normal of every origin.
    """
    box_min, box_max = scene_boxes()
    n_rays = ray_count_sqrt * ray_count_sqrt

    # Stratified samples on the unit square, the same set for every origin but rotated around the normal per origin
    cells = (np.stack(np.meshgrid(np.arange(ray_count_sqrt), np.arange(ray_count_sqrt), indexing='ij'), axis=-1).reshape(-1, 2)
             + rng.random((n_rays, 2))) / ray_count_sqrt
    radius = np.sqrt(cells[:, 0])
    angle = cells[:, 1] * 2.0 * np.pi
    height = np.sqrt(1.0 - cells[:, 0])

    visibility = np.ones(len(origins))

    for start in range(0, len(origins), chunk):
        o = origins[start:start + chunk].astype(np.float32)
        ax = axis[start:start + chunk]
        sg = sign[start:start + chunk].astype(np.float32)
        m = len(o)

        rotation = rng.random(m) * 2.0 * np.pi
        phi = angle[None, :] + rotation[:, None]
        local = np.stack([radius[None, :] * np.cos(phi), radius[None, :] * np.sin(phi), np.broadcast_to(height[None, :], phi.shape)], axis=-1).astype(np.float32)

        # Tangent frame of an axis aligned normal: the two other axes
        direction = np.empty((m, n_rays, 3), dtype=np.float32)
        rows = np.arange(m)
        direction[rows, :, ax] = local[:, :, 2] * sg[:, None]
        direction[rows, :, (ax + 1) % 3] = local[:, :, 0]
        direction[rows, :, (ax + 2) % 3] = local[:, :, 1]

        # Avoid divisions by zero for rays parallel to a slab
        safe = np.where(np.abs(direction) < 1e-9, np.float32(1e-9), direction)
        inverse = 1.0 / safe

        # Ground plane
        t_ground = (GROUND - o[:, None, 2]) * inverse[:, :, 2]
        hit = (direction[:, :, 2] < 0.0) & (t_ground > 0.0) & (t_ground <= RADIUS)

        # Boxes: slab test
        for b in range(len(box_min)):
            t1 = (box_min[b].astype(np.float32)[None, None, :] - o[:, None, :]) * inverse
            t2 = (box_max[b].astype(np.float32)[None, None, :] - o[:, None, :]) * inverse
            t_near = np.minimum(t1, t2).max(axis=2)
            t_far = np.maximum(t1, t2).min(axis=2)
            hit |= (t_far >= np.maximum(t_near, 0.0)) & (t_near <= RADIUS)

        visibility[start:start + chunk] = 1.0 - hit.mean(axis=1)

    return visibility


def load_geometry(engine, out_dir):
    """World position, normal and validity of every pixel for the view of CAMERA. Cached."""
    key = hashlib.sha1(json.dumps([SCENE, CAMERA, WIDTH, HEIGHT, 'pixel centers']).encode()).hexdigest()
    cache = os.path.join(out_dir, 'geometry.npz')
    cache_key = os.path.join(out_dir, 'geometry.key')
    if os.path.isfile(cache) and os.path.isfile(cache_key) and open(cache_key).read() == key:
        data = np.load(cache)
        return data['position'], data['normal'], data['valid']

    position, normal, valid = capture_geometry(engine, out_dir)
    np.savez_compressed(cache, position=position, normal=normal, valid=valid)
    open(cache_key, 'w').write(key)
    return position, normal, valid


def compute_truth(engine, out_dir):
    """Ray traced visibility of every pixel for the view of CAMERA. Cached, as it only depends on the scene."""
    key = hashlib.sha1(json.dumps([SCENE, CAMERA, RADIUS, WIDTH, HEIGHT, 'pixel centers']).encode()).hexdigest()
    cache = os.path.join(out_dir, 'truth.npy')
    cache_key = os.path.join(out_dir, 'truth.key')
    if os.path.isfile(cache) and os.path.isfile(cache_key) and open(cache_key).read() == key:
        return np.load(cache)

    position, normal, valid = load_geometry(engine, out_dir)
    points = position[valid]

    # The captured positions have to lie on the surfaces of the scene description, otherwise the truth would be
    # traced against something else than what the engine rendered.
    scene_distance, box_distance = distance_to_scene(points)
    near = np.linalg.norm(points - np.array(CAMERA[0:3]), axis=1) < 30.0
    deviation = np.abs(scene_distance[near])
    print('geometry check: %d pixels within 30 m, distance to the scene description: median %.1f mm, 99%% %.1f mm, max %.1f mm'
          % (near.sum(), np.median(deviation) * 1e3, np.percentile(deviation, 99) * 1e3, deviation.max() * 1e3))
    if np.percentile(deviation, 99) > 0.02:
        sys.exit('the captured geometry does not match the scene description')

    # Axis aligned normals. Pixels on an edge get the normal of the GBuffer snapped to its dominant axis.
    n = normal[valid]
    axis = np.abs(n).argmax(axis=1)
    sign = np.sign(n[np.arange(len(n)), axis])

    # Only pixels that can be occluded at all need rays: the flat ground far away from every box sees the whole sky
    needs_rays = (box_distance < RADIUS + 0.05)
    origins = points[needs_rays].copy()

    # Reconstructed positions can end up slightly inside of a box on faces seen at a grazing angle.
    # Move every origin along its normal onto the surface of the scene description, then 5 mm away from it.
    correction = np.clip(-scene_distance[needs_rays], -0.05, 0.05) + 0.005
    origins[np.arange(len(origins)), axis[needs_rays]] += sign[needs_rays] * correction

    started = time.time()
    visibility_valid = np.ones(len(points))
    visibility_valid[needs_rays] = trace_visibility(origins, axis[needs_rays], sign[needs_rays], np.random.default_rng(1))
    print('traced %d pixels with 1024 rays each in %.0fs' % (needs_rays.sum(), time.time() - started))

    truth = np.ones((HEIGHT, WIDTH))
    truth[valid] = visibility_valid

    np.save(cache, truth)
    open(cache_key, 'w').write(key)
    Image.fromarray((np.clip(truth, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)).save(os.path.join(out_dir, 'truth.png'))
    return truth


# ---------------------------------------------------------------------------------------------------------------------
# Metrics

def to_visibility(rgb, srgb=False):
    """Visibility in [0, 1] from a capture of r_ssdoDebug 1."""
    value = rgb[..., 0].astype(np.float64) / 255.0
    if srgb:
        value = np.where(value <= 0.04045, value / 12.92, ((value + 0.055) / 1.055) ** 2.4)
    return value


def load_visibility(path, srgb=False):
    return to_visibility(read_capture(path), srgb)


def box_blur(image, radius):
    """Mean over a (2 * radius + 1)^2 window, clamped at the borders."""
    padded = np.pad(image, radius, mode='edge')
    summed = np.cumsum(np.cumsum(padded, axis=0), axis=1)
    summed = np.pad(summed, ((1, 0), (1, 0)))
    size = 2 * radius + 1
    h, w = image.shape
    return (summed[size:size + h, size:size + w] - summed[:h, size:size + w] - summed[size:size + h, :w] + summed[:h, :w]) / (size * size)


def compare(reference, image):
    """Error of an image against a reference.

    mse:      mean squared error over the whole frame
    bias:     mean difference, positive = brighter (less occlusion) than the reference
    rmse_occ: RMS error where the reference is occluded at all
    grain:    pixel scale noise: RMS of the image minus its 5 pixel box blur
    blotch:   larger structures: RMS of the difference between the 5 and the 17 pixel box blur of the image
    sharp:    how much of the detail of the reference the image keeps: energy of the image minus its 17 pixel box blur
              relative to the same of the reference, where the reference has such detail (1 = as sharp as the truth)

    Grain and blotch are measured on the image itself, but only where the reference has no detail of that size
    (so edges of real occlusion don't count as noise), and the remaining detail of the reference is subtracted.
    """
    error = image - reference
    occluded = reference < 0.99

    def detail(x):
        fine = box_blur(x, 2)
        return x - fine, fine - box_blur(x, 8)

    grain, blotch = detail(image)
    ref_grain, ref_blotch = detail(reference)

    def excess(values, ref_values):
        smooth = np.abs(ref_values) < 0.01
        return float(np.sqrt(max(np.mean(values[smooth] ** 2) - np.mean(ref_values[smooth] ** 2), 0.0)))

    ref_detail = reference - box_blur(reference, 8)
    img_detail = image - box_blur(image, 8)
    edges = np.abs(ref_detail) > 0.05
    sharp = float(np.sqrt(np.mean(img_detail[edges] ** 2) / np.mean(ref_detail[edges] ** 2))) if edges.any() else 1.0

    return {
        'mse': float(np.mean(error ** 2)),
        'bias': float(np.mean(error)),
        'rmse_occ': float(np.sqrt(np.mean(error[occluded] ** 2))) if occluded.any() else 0.0,
        'grain': excess(grain, ref_grain),
        'blotch': excess(blotch, ref_blotch),
        'sharp': sharp,
    }


def format_table(rows):
    lines = ['| case | MSE x1e4 | bias | RMSE (occluded) | grain x1e3 | blotch x1e3 | sharpness |', '|---|---|---|---|---|---|---|']
    for name, m in rows:
        lines.append('| %s | %.2f | %+.4f | %.4f | %.2f | %.2f | %.2f |'
                     % (name, m['mse'] * 1e4, m['bias'], m['rmse_occ'], m['grain'] * 1e3, m['blotch'] * 1e3, m['sharp']))
    return '\n'.join(lines)


def cmd_compare(args):
    reference = np.load(args.ref) if args.ref.endswith('.npy') else load_visibility(args.ref, args.srgb)
    rows = [(os.path.splitext(os.path.basename(p))[0], compare(reference, load_visibility(p, args.srgb))) for p in args.images]
    print(format_table(rows))


def calibrate(engine, out_dir):
    """The debug view writes values unchanged if a constant 0.5 comes back as 127 or 128, and sRGB encoded if it comes back as 188."""
    calibration = run_case(engine, 'calibration', {'r_ssdoDebug': 9}, out_dir, 10)
    level = int(np.median(read_capture(calibration)[..., 0]))
    srgb = abs(level - 188) < abs(level - 128)
    print('calibration: 0.5 is captured as %d -> %s' % (level, 'sRGB encoded' if srgb else 'linear'))
    return srgb


# ---------------------------------------------------------------------------------------------------------------------
# Static camera

SPATIAL = {'r_ssdoCTTemporal': 0}
TEMPORAL = {'r_ssdoCTTemporal': 1}

SUITE = [
    # name, cvars, frames to wait before capturing
    ('ssdo', {'r_ssdoMethod': 0, 'r_ssdoHalfRes': 0}, 30),
    # Single frame, spatial filter only
    ('cortao_8', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 0, **SPATIAL}, 30),
    ('cortao_16', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 2, **SPATIAL}, 30),
    ('cortao_32', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 4, **SPATIAL}, 30),
    ('ctdo_8', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 0, **SPATIAL}, 30),
    ('ctdo_16', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, **SPATIAL}, 30),
    ('ctdo_32', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 4, **SPATIAL}, 30),
    # Accumulated over frames
    ('cortao_8_temporal', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 0, **TEMPORAL}, 90),
    ('cortao_16_temporal', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 2, **TEMPORAL}, 90),
    ('ctdo_8_temporal', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 0, **TEMPORAL}, 90),
    ('ctdo_16_temporal', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, **TEMPORAL}, 90),
]


# Parameters whose defaults were taken over rather than measured, one at a time around the default (16 samples)
SWEEP = []
for boost in (0, 0.25, 0.5, 0.75, 1):
    for method, method_name in ((1, 'cortao'), (2, 'ctdo')):
        SWEEP.append(('%s_16_backface%03d' % (method_name, boost * 100),
                      {'r_ssdoMethod': method, 'r_ssdoCTQuality': 2, 'r_ssdoCTBackfaceBoost': boost, **SPATIAL}, 30))
for frames in (4, 8, 16, 32, 64):
    # The exponential average needs a few window lengths to settle
    SWEEP.append(('ctdo_16_temporal%02d' % frames,
                  {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, 'r_ssdoCTTemporalFrames': frames, **TEMPORAL}, max(90, 6 * frames)))


def cmd_suite(args):
    run_static(args, SUITE, 'results.md')


def cmd_sweep(args):
    run_static(args, SWEEP, 'results_sweep.md')


def run_static(args, cases, report_name):
    selected = [case for case in cases if not args.only or case[0] in args.only]
    extra = parse_cvars(args.cvars)

    srgb = calibrate(args.engine, args.out)
    truth = compute_truth(args.engine, args.out)

    rows = []
    for name, cvars, settle in selected:
        merged = dict(cvars)
        merged.update(extra)
        rows.append((name, compare(truth, load_visibility(run_case(args.engine, name, merged, args.out, settle), srgb))))
        print('captured', name)

    report = '\nStatic camera, against the geometric truth (ray traced boxes, radius %g m):\n\n%s\n' % (RADIUS, format_table(rows))
    print(report)
    open(os.path.join(args.out, report_name), 'w').write(report)


# ---------------------------------------------------------------------------------------------------------------------
# Moving camera and flicker

MOTION_CASES = [
    ('ssdo', {'r_ssdoMethod': 0, 'r_ssdoHalfRes': 0}),
    ('cortao_16', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 2, **SPATIAL}),
    ('ctdo_16', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, **SPATIAL}),
    ('cortao_16_temporal', {'r_ssdoMethod': 1, 'r_ssdoCTQuality': 2, **TEMPORAL}),
    ('ctdo_16_temporal', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, **TEMPORAL}),
    ('ctdo_8_temporal', {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 0, **TEMPORAL}),
]

FRAMES_BEFORE = 3
FRAMES_AFTER = 24

# Frames the camera takes for the way from MOTION_START to CAMERA (about 1.9 m and 14 degrees)
MOTION_SPEEDS = (('slow', 36), ('fast', 9))


def motion_poses(frame_count):
    start, end = np.array(MOTION_START), np.array(CAMERA)
    return [tuple(start + (end - start) * (i / frame_count)) for i in range(frame_count + 1)]


def camera_axes(pose):
    """Right, forward and up axis of the camera for a pose of e_CameraGoto (rotation order of Matrix33::CreateRotationXYZ)."""
    ax, ay, az = np.radians(pose[3:6])
    sx, cx, sy, cy, sz, cz = np.sin(ax), np.cos(ax), np.sin(ay), np.cos(ay), np.sin(az), np.cos(az)
    matrix = np.array([[cy * cz, cz * sx * sy - cx * sz, cx * cz * sy + sx * sz],
                       [cy * sz, cx * cz + sx * sy * sz, -cz * sx + cx * sy * sz],
                       [-sy, cy * sx, cx * cy]])
    return matrix[:, 0], matrix[:, 1], matrix[:, 2]


def project(points, pose, focal):
    """Pixel coordinates (x, y) of world positions for a camera pose. The camera looks along its forward axis."""
    right, forward, up = camera_axes(pose)
    relative = points - np.array(pose[0:3])
    depth = relative @ forward
    x = WIDTH * 0.5 + focal * (relative @ right) / depth
    y = HEIGHT * 0.5 - focal * (relative @ up) / depth
    return x, y, depth


def fit_focal_length(position, valid):
    """Focal length in pixels of the view of CAMERA, from the captured world positions. Also returns the RMS residual."""
    right, forward, up = camera_axes(CAMERA)
    ys, xs = np.nonzero(valid)
    relative = position[valid] - np.array(CAMERA[0:3])
    depth = relative @ forward

    # Pixel centers against the tangents of the view angles
    tangent = np.concatenate([(relative @ right) / depth, -(relative @ up) / depth])
    offset = np.concatenate([xs + 0.5 - WIDTH * 0.5, ys + 0.5 - HEIGHT * 0.5])
    focal = float(tangent @ offset / (tangent @ tangent))
    return focal, float(np.sqrt(np.mean((tangent * focal - offset) ** 2)))


def sample_bilinear(image, x, y):
    """Samples an image (h, w) or (h, w, c) at pixel coordinates, where (0.5, 0.5) is the center of the first pixel."""
    fx = np.clip(x - 0.5, 0.0, WIDTH - 1.001)
    fy = np.clip(y - 0.5, 0.0, HEIGHT - 1.001)
    x0, y0 = fx.astype(np.int64), fy.astype(np.int64)
    wx, wy = fx - x0, fy - y0
    if image.ndim == 3:
        wx, wy = wx[..., None], wy[..., None]
    return (image[y0, x0] * (1 - wx) * (1 - wy) + image[y0, x0 + 1] * wx * (1 - wy)
            + image[y0 + 1, x0] * (1 - wx) * wy + image[y0 + 1, x0 + 1] * wx * wy)


def warp_from_previous(position, valid, previous_pose, focal):
    """For every pixel of the view of CAMERA: where the same surface point was on screen for the previous pose."""
    x, y, depth = project(position.reshape(-1, 3), previous_pose, focal)
    x, y, depth = x.reshape(HEIGHT, WIDTH), y.reshape(HEIGHT, WIDTH), depth.reshape(HEIGHT, WIDTH)
    inside = valid & (depth > 0.1) & (x > 1.0) & (x < WIDTH - 1.0) & (y > 1.0) & (y < HEIGHT - 1.0)
    return x, y, inside


def cmd_motion(args):
    """The camera travels to the pose the truth was traced for. The frame it arrives in still carries whatever the
    method accumulated on the way, so its error against the truth shows what the motion costs."""
    selected = [case for case in MOTION_CASES if not args.only or case[0] in args.only]
    extra = parse_cvars(args.cvars)

    srgb = calibrate(args.engine, args.out)
    truth = compute_truth(args.engine, args.out)

    # Positions far away are not reliable (the fixed point encoding wraps outside of the level) and don't matter here
    position, _, valid = load_geometry(args.engine, args.out)
    valid = valid & (np.linalg.norm(position - np.array(CAMERA[0:3]), axis=2) < 40.0)
    focal, residual = fit_focal_length(position, valid)
    print('camera model: focal length %.1f pixels, the captured positions project to their pixels within %.2f pixels RMS' % (focal, residual))
    if residual > 0.5:
        sys.exit('the camera model does not match the captured positions')

    report = ''
    for speed, frame_count in MOTION_SPEEDS:
        poses = motion_poses(frame_count)
        step = np.array(poses[1]) - np.array(poses[0])

        # Which captured frame shows the final pose first? The GBuffer normals are free of noise, so the frames
        # of the resting camera are identical and the last frame that differs from them is the last one in motion.
        normals = run_sequence(args.engine, 'motion_alignment', {'r_ssdoDebug': 6}, poses, FRAMES_BEFORE, FRAMES_AFTER)
        moving = [i for i, frame in enumerate(normals) if np.abs(frame.astype(np.int32) - normals[-1].astype(np.int32)).mean() > 0.01]
        arrival = (max(moving) + 1) if moving else 0
        print('%s: %d frames captured, the camera arrives in frame %d' % (speed, len(normals), arrival))
        if not moving or arrival + 16 >= len(normals):
            sys.exit('could not find the arrival frame in the captured sequence')

        # Crawl: occlusion belongs to the surface, so a point should keep its value from one frame to the next while
        # the camera moves. The last frame in motion is warped to the view of the arrival frame through the known
        # geometry, and only compared where both frames see the same surface (checked with the normals).
        warp_x, warp_y, inside = warp_from_previous(position, valid, poses[-2], focal)
        normal_now = normals[arrival].astype(np.float64) / 255.0
        normal_before = sample_bilinear(normals[arrival - 1].astype(np.float64) / 255.0, warp_x, warp_y)
        same_surface = inside & (np.abs(normal_now - normal_before).max(axis=2) < 0.02)
        print('%s: %.1f%% of the pixels show the same surface in both frames' % (speed, 100.0 * same_surface.sum() / valid.sum()))

        motion_rows, settle_rows, crawl_rows = [], [], []
        for name, cvars in selected:
            merged = dict(cvars)
            merged.update(extra)

            frames = [to_visibility(f, srgb) for f in run_sequence(args.engine, name, merged, poses, FRAMES_BEFORE, FRAMES_AFTER)]
            if len(frames) != len(normals):
                print('  %s: %d frames instead of %d, the alignment may be off' % (name, len(frames), len(normals)))

            motion_rows.append((name, compare(truth, frames[arrival])))

            # Part of the change is the bilinear resampling of the previous frame; warping the frame itself by the same
            # amount and back is not possible here, so the plain values are reported and the smooth SSDO serves as a baseline.
            change = frames[arrival] - sample_bilinear(frames[arrival - 1], warp_x, warp_y)
            crawl_rows.append((name, float(np.sqrt(np.mean(change[same_surface] ** 2)))))
            settle_rows.append((name, [float(np.mean((frames[arrival + k] - truth) ** 2)) for k in (0, 1, 2, 4, 8, 16)]))
            Image.fromarray((frames[arrival] * 255.0 + 0.5).astype(np.uint8)).save(os.path.join(args.out, 'motion_%s_%s.png' % (speed, name)))
            print('captured', speed, name)

        report += '\nMoving camera (%s: %.1f cm and %.2f degrees per frame), the frame in which it arrives at the pose of the truth:\n\n%s\n' % (
            speed, np.linalg.norm(step[0:3]) * 100.0, abs(step[5]), format_table(motion_rows))

        report += '\nCrawl (%s): RMS change of the same surface points between the last two frames of the motion, x1e3:\n\n| case | crawl |\n|---|---|\n' % speed
        for name, value in crawl_rows:
            report += '| %s | %.2f |\n' % (name, value * 1e3)

        report += '\nMSE x1e4 against the truth in the frames after the camera stopped (%s):\n\n' % speed
        report += '| case | arrival | +1 | +2 | +4 | +8 | +16 |\n|---|---|---|---|---|---|---|\n'
        for name, values in settle_rows:
            report += '| %s | %s |\n' % (name, ' | '.join('%.2f' % (v * 1e4) for v in values))

    # Flicker: consecutive frames of a resting camera after everything has settled
    report += '\nFlicker of a resting camera (RMS over 8 consecutive frames, x1e3):\n\n| case | flicker |\n|---|---|\n'
    for name, cvars in selected:
        merged = dict(cvars)
        merged.update(extra)
        resting = np.stack([to_visibility(f, srgb) for f in run_sequence(args.engine, name + '_flicker', merged, [CAMERA], 0, 8, settle_frames=90)])
        report += '| %s | %.2f |\n' % (name, float(np.sqrt(np.mean(resting.var(axis=0)))) * 1e3)
        print('captured flicker', name)

    print(report)
    open(os.path.join(args.out, 'results_motion.md'), 'w').write(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)

    def add_engine(p):
        p.add_argument('--engine', default=os.environ.get('SSDO_EVAL_ENGINE'), required='SSDO_EVAL_ENGINE' not in os.environ,
                       help='binary engine directory (or set SSDO_EVAL_ENGINE)')

    p = sub.add_parser('setup', help='create the test project inside the engine directory')
    add_engine(p)
    p.set_defaults(func=cmd_setup)

    p = sub.add_parser('deploy', help='copy the renderer DLLs and the shader of this repository into the engine directory')
    add_engine(p)
    p.set_defaults(func=cmd_deploy)

    p = sub.add_parser('run', help='capture one frame with the given cvars (options have to come before the cvars)')
    add_engine(p)
    p.add_argument('--name', required=True)
    p.add_argument('--out', default=DEFAULT_OUT)
    p.add_argument('--settle-frames', type=int, default=30)
    p.add_argument('cvars', nargs='*', help='cvar=value')
    p.set_defaults(func=cmd_run)

    for name, func, text in (('suite', cmd_suite, 'static camera: compute the truth, capture all methods and print the error table'),
                             ('sweep', cmd_sweep, 'static camera: back face boost and length of the temporal accumulation, one value at a time'),
                             ('motion', cmd_motion, 'moving camera and flicker of the temporal accumulation')):
        p = sub.add_parser(name, help=text)
        add_engine(p)
        p.add_argument('--out', default=DEFAULT_OUT)
        p.add_argument('--only', nargs='*', help='names of the cases to run')
        p.add_argument('cvars', nargs='*', help='cvar=value applied to every case')
        p.set_defaults(func=func)

    p = sub.add_parser('compare', help='error of captured images against a reference image or truth.npy')
    p.add_argument('--ref', required=True)
    p.add_argument('--srgb', action='store_true', help='captures are sRGB encoded')
    p.add_argument('images', nargs='+')
    p.set_defaults(func=cmd_compare)

    args = parser.parse_args()
    args.func(args)


if __name__ == '__main__':
    main()
