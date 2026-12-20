# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy", "pillow"]
# ///
"""A Cornell box for looking at the voxel GI (SVOGI, e_svoTI_*) and the hand-over of the screen space rays.

    uv run Tools/SSDOEval/cornell_box.py setup --engine <engine dir>
    uv run Tools/SSDOEval/cornell_box.py play  --engine <engine dir> [cvar=value ...]
    uv run Tools/SSDOEval/cornell_box.py shot  --engine <engine dir> --name test [cvar=value ...]
    uv run Tools/SSDOEval/cornell_box.py motion --engine <engine dir>

'play' starts the launcher and leaves it open: the voxel GI is switched on after the level has loaded, the rest is
up to the console. 'shot' captures one frame from the fixed camera and quits.
Deploy the binaries first (ssdo_eval.py deploy).
"""

import argparse
import math
import os
import shutil
import subprocess
import sys
import uuid
import zipfile

import ssdo_eval
import svogi_eval

ssdo_eval.PROJECT_NAME = '_cornell_box'

DEFAULT_OUT = os.path.join(ssdo_eval.DEFAULT_OUT, 'cornell')

GROUND = ssdo_eval.GROUND

# Inner size of the box and thickness of its walls. The open side faces -y.
SIZE = 4.0
WALL = 0.3
CENTER_X, FRONT_Y = 510.0, 518.0
CENTER_Y = FRONT_Y + SIZE * 0.5
FLOOR = WALL

# Linear albedo of the classic box
MATERIALS = {
    'cornell_white': (0.73, 0.73, 0.73),
    'cornell_red': (0.63, 0.065, 0.05),
    'cornell_green': (0.14, 0.45, 0.091),
}

# Boxes as (name, center x, center y, height of the center above the ground, size x, size y, size z, yaw in degrees, material)
OUTER = SIZE + 2.0 * WALL
SCENE = [
    ('Floor', CENTER_X, CENTER_Y, WALL * 0.5, OUTER, SIZE, WALL, 0.0, 'cornell_white'),
    ('Ceiling', CENTER_X, CENTER_Y, FLOOR + SIZE + WALL * 0.5, OUTER, SIZE, WALL, 0.0, 'cornell_white'),
    ('Back', CENTER_X, FRONT_Y + SIZE + WALL * 0.5, OUTER * 0.5, OUTER, WALL, OUTER, 0.0, 'cornell_white'),
    ('Left', CENTER_X - (SIZE + WALL) * 0.5, CENTER_Y, FLOOR + SIZE * 0.5, WALL, SIZE, SIZE, 0.0, 'cornell_red'),
    ('Right', CENTER_X + (SIZE + WALL) * 0.5, CENTER_Y, FLOOR + SIZE * 0.5, WALL, SIZE, SIZE, 0.0, 'cornell_green'),
    ('Short', CENTER_X + 0.8, CENTER_Y - 0.7, FLOOR + 0.6, 1.2, 1.2, 1.2, -18.0, 'cornell_white'),
    ('Tall', CENTER_X - 0.8, CENTER_Y + 0.7, FLOOR + 1.2, 1.2, 1.2, 2.4, 18.0, 'cornell_white'),
]

# Point light below the ceiling as (x, y, height above the ground, radius, diffuse multiplier)
LIGHT = (CENTER_X, CENTER_Y, FLOOR + SIZE - 0.6, 12.0, 6.0)

CAMERA = (CENTER_X, FRONT_Y - 3.9, GROUND + FLOOR + SIZE * 0.5, 0.0, 0.0, 0.0)
ssdo_eval.CAMERA = CAMERA

# Full GI: the light bounced off the walls is what the box is for, and it has to reach across the box
CORNELL_CVARS = {
    'e_svoTI_IntegrationMode': 2,
    'e_svoTI_ConeMaxLength': 12,
    'e_svoTI_NumberOfBounces': 2,
    # svogi_eval.py switches the bounced light off for its measurement. With 1 the light of the point light comes back
    # from the voxels so strong that the box is washed out and its shadows are gone.
    'e_svoTI_InjectionMultiplier': 0.25,
}

RENDER_CVARS = {
    'r_ssdoMethod': 2,
    'r_ssdoCTRays': 32,
    'r_ssdoCTVoxelHandoff': 1,
    'r_ssdoCTVoxelHandoffCarve': 1,
    'r_ssdoDebug': 0,
}

MATERIAL_TEMPLATE = '''<Material MtlFlags="524288" Shader="Illum" GenMask="80000000" StringGenMask="%SUBSURFACE_SCATTERING" SurfaceType="mat_concrete" MatTemplate="" Diffuse="{r},{g},{b}" Specular="0.04,0.04,0.04" Opacity="1" Shininess="10" vertModifType="0" LayerAct="1">
 <Textures>
  <Texture Map="Diffuse" File="%engine%/EngineAssets/TextureMsg/color_white.dds"/>
 </Textures>
 <PublicParams EmittanceMapGamma="1" SSSIndex="0"/>
</Material>
'''

LIGHT_TEMPLATE = '''  <Entity Name="CornellLight" Pos="{x},{y},{z}" EntityClass="Entity" EntityId="{eid}" EntityGuid="{guid1}" Layer="Main">
   <Properties />
   <Components>
    <Component CryXmlVersion="2" TypeGUID="0a86908d-642f-4590-acef-484e8e39f31b" TypeName="Cry::DefaultComponents::CPointLightComponent" GUID="{guid2}" Name="" UserAdded="true">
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
     <properties Active="true" Radius="{radius}" ViewDistance="100">
      <Color DiffMult="{intensity}" SpecMult="1">
       <Color r="1" g="0.95" b="0.85" a="1"/>
      </Color>
      <Shadows ShadowSpec="Low" ShadowBias="1" ShadowSlopeBias="1" ShadownResolution="1" ShadowUpdateMin="4" ShadowMinRes="0" ShadowUpdateRatio="1"/>
      <Options AttenuationBulbSize="0.1" IgnoreVisAreas="false" AffectVolumetricFog="true" VolumetricFogOnly="false" OnlyAffectThisArea="true" LinkToSkyColor="false" Ambient="false" FogRadialLobe="0" GIMode="DynamicLight"/>
     </properties>
    </Component>
   </Components>
  </Entity>
'''


def build_mission_xml(original):
    text = original.decode('utf-8')

    template = ssdo_eval.ENTITY_TEMPLATE.replace('GIMode="None"', 'GIMode="StaticVoxelization"')
    assert 'GIMode="StaticVoxelization"' in template
    assert template.count(' Scale=') == 1
    template = template.replace(' Scale=', ' Rotate="{rotate}" Scale=')

    entities = ''
    for i, (name, x, y, height, sx, sy, sz, yaw, material) in enumerate(SCENE):
        half = math.radians(yaw) * 0.5
        entities += template.format(name='Cornell' + name, x=x, y=y, z=GROUND + height, sx=sx, sy=sy, sz=sz, eid=100 + i,
                                    rotate='%.6f,0,0,%.6f' % (math.cos(half), math.sin(half)),
                                    guid1=uuid.uuid5(uuid.NAMESPACE_OID, 'cornell-entity-%d' % i),
                                    guid2=uuid.uuid5(uuid.NAMESPACE_OID, 'cornell-component-%d' % i),
                                    mesh=ssdo_eval.CUBE, material='objects/%s.mtl' % material)

    entities += LIGHT_TEMPLATE.format(x=LIGHT[0], y=LIGHT[1], z=GROUND + LIGHT[2], radius=LIGHT[3], intensity=LIGHT[4], eid=200,
                                      guid1=uuid.uuid5(uuid.NAMESPACE_OID, 'cornell-light-entity'),
                                      guid2=uuid.uuid5(uuid.NAMESPACE_OID, 'cornell-light-component'))

    assert text.count(' </Objects>') == 1
    text = text.replace(' </Objects>', entities + ' </Objects>')

    # e_CameraGoto only overrides the camera in place when the player is within 10 m of the requested position
    spawn_old = '<Entity Name="SpawnPoint" Pos="510,516,34"'
    assert text.count(spawn_old) == 1
    return text.replace(spawn_old, '<Entity Name="SpawnPoint" Pos="%g,%g,%g"' % CAMERA[0:3]).encode('utf-8')


def cmd_setup(args):
    engine = args.engine
    template = os.path.join(engine, 'Templates', 'schematyc', 'Blank')
    project = ssdo_eval.project_dir(engine)

    if os.path.isdir(project):
        shutil.rmtree(project)
    shutil.copytree(template, project)

    objects = os.path.join(project, 'Assets', 'objects')
    os.makedirs(objects, exist_ok=True)
    for name, (r, g, b) in MATERIALS.items():
        open(os.path.join(objects, name + '.mtl'), 'w', newline='\n').write(MATERIAL_TEMPLATE.format(r=r, g=g, b=b))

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


def merged_cvars(pairs):
    cvars = dict(RENDER_CVARS)
    cvars.update(CORNELL_CVARS)
    cvars.update(ssdo_eval.parse_cvars(pairs))
    return cvars


def cmd_shot(args):
    print(svogi_eval.shot(args.engine, args.name, merged_cvars(args.cvars), args.out, args.voxelize_seconds))


def cmd_play(args):
    """Starts the launcher with the voxel GI switched on after the load and leaves it running."""
    engine = args.engine
    ssdo_eval.require_idle_engine(engine)
    project = ssdo_eval.project_dir(engine)
    if not os.path.isdir(project):
        sys.exit("test project missing, run 'setup' first")

    late = dict(svogi_eval.SVOGI_CVARS)
    early = dict(ssdo_eval.BASE_CVARS)
    early.update(svogi_eval.BASE_CVARS)
    early['r_DisplayInfo'] = 1
    for key, value in merged_cvars(args.cvars).items():
        (late if key.startswith('e_svo') else early)[key] = value

    # See ssdo_eval.launch() for the padding
    text = '\n'.join(['wait_seconds 12'] + ['%s %s' % item for item in late.items()]) + '\n'
    while (len(text) + 1) % 8 != 4:
        text += ' '
    open(os.path.join(project, 'ssdo_eval_run.cfg'), 'w', newline='\n').write(text)

    command = [os.path.join(engine, 'bin', 'win_x64', 'GameLauncher.exe'), '-project', os.path.join(project, 'Game.cryproject')]
    for key, value in early.items():
        command += ['+' + key, str(value)]
    command += ['+exec', 'ssdo_eval_run.cfg']
    subprocess.Popen(command, cwd=os.path.join(engine, 'bin', 'win_x64'))
    print('launcher started, the voxel GI switches on 12 seconds after the start')


# The camera comes in from the side, 1.5 m and 12 degrees in MOTION_FRAMES frames
MOTION_START = (CAMERA[0] - 1.5, CAMERA[1], CAMERA[2], 0.0, 0.0, -12.0)
MOTION_FRAMES = 12
MOTION_BEFORE = 3
MOTION_AFTER = 40

MOTION_CASES = [
    ('stock', {'r_ssdoCTVoxelHandoff': 0, 'r_ssdoCTVoxelHandoffCarve': 0}),
    ('carve', {'r_ssdoCTVoxelHandoff': 0, 'r_ssdoCTVoxelHandoffCarve': 1}),
    ('handoff', {'r_ssdoCTVoxelHandoff': 1, 'r_ssdoCTVoxelHandoffBounce': 0, 'r_ssdoCTVoxelHandoffCarve': 0}),
    ('handoff_bounce', {'r_ssdoCTVoxelHandoff': 1, 'r_ssdoCTVoxelHandoffBounce': 1, 'r_ssdoCTVoxelHandoffCarve': 0}),
    ('handoff_bounce_carve', {'r_ssdoCTVoxelHandoff': 1, 'r_ssdoCTVoxelHandoffBounce': 1, 'r_ssdoCTVoxelHandoffCarve': 1}),
]


def sequence(engine, name, cvars, voxelize_seconds):
    """The camera travels to CAMERA and rests there. Returns the frames from MOTION_BEFORE poses before the arrival on."""
    import glob
    late = dict(svogi_eval.SVOGI_CVARS)
    early = dict(svogi_eval.BASE_CVARS)
    for key, value in cvars.items():
        (late if key.startswith('e_svo') else early)[key] = value

    start, end = MOTION_START, CAMERA
    poses = [tuple(start[k] + (end[k] - start[k]) * i / MOTION_FRAMES for k in range(6)) for i in range(MOTION_FRAMES + 1)]

    lines = ['wait_seconds 12'] + ['%s %s' % item for item in late.items()]
    lines += [ssdo_eval.goto(poses[0]), 'wait_seconds %d' % voxelize_seconds, ssdo_eval.goto(poses[0]), 'wait_frames 120']
    for i, pose in enumerate(poses):
        if i == len(poses) - 1 - MOTION_BEFORE:
            lines += ['capture_file_format tga', 'capture_folder %USER%/ssdo_eval/sequence', 'capture_frames 1']
        lines += [ssdo_eval.goto(pose), 'wait_frames 1']
    lines += ['wait_frames %d' % MOTION_AFTER, 'capture_frames 0', 'wait_seconds 1', 'quit']

    for d in ssdo_eval.capture_dirs(engine):
        shutil.rmtree(os.path.join(d, 'sequence'), ignore_errors=True)
    ssdo_eval.launch(engine, name, early, lines)
    files = sorted(f for d in ssdo_eval.capture_dirs(engine) for f in glob.glob(os.path.join(glob.escape(d), 'sequence', '*.tga')))
    if not files:
        sys.exit('%s: no frames were captured' % name)
    return [ssdo_eval.read_capture(f) for f in files]


def cmd_motion(args):
    """What the motion of the camera leaves behind: every frame from the arrival on against the last one, in which
    everything has settled. The voxel GI accumulates over frames by itself, so the stock case is the baseline."""
    import numpy as np
    from PIL import Image

    os.makedirs(args.out, exist_ok=True)

    # The normals of the GBuffer are free of noise: the first frame equal to the last is the arrival
    normals = sequence(args.engine, 'motion_alignment', {**merged_cvars([]), 'r_ssdoDebug': 6, 'r_ssdoCTVoxelHandoff': 0}, args.voxelize_seconds)
    moving = [i for i, f in enumerate(normals) if np.abs(f.astype(np.int32) - normals[-1].astype(np.int32)).mean() > 0.01]
    arrival = (max(moving) + 1) if moving else 0
    print('%d frames, the camera arrives in frame %d' % (len(normals), arrival))
    if not moving or arrival + 17 > len(normals):
        sys.exit('could not find the arrival frame')

    offsets = (0, 1, 2, 4, 8, 16)
    report = '\nMean absolute difference to the settled picture (0..255) in the frames after the camera stopped:\n\n'
    report += '| case | ' + ' | '.join('arrival' if k == 0 else '+%d' % k for k in offsets) + ' |\n|---|' + '---|' * len(offsets) + '\n'
    for name, cvars in MOTION_CASES:
        if args.only and name not in args.only:
            continue
        frames = sequence(args.engine, 'motion_' + name, {**merged_cvars(args.cvars), **cvars}, args.voxelize_seconds)
        last = frames[-1].astype(np.float64)
        values = [float(np.abs(frames[arrival + k].astype(np.float64) - last).mean()) for k in offsets]
        report += '| %s | %s |\n' % (name, ' | '.join('%.2f' % v for v in values))
        Image.fromarray(frames[arrival]).save(os.path.join(args.out, 'motion_%s_arrival.png' % name))
        Image.fromarray(frames[-1]).save(os.path.join(args.out, 'motion_%s_settled.png' % name))
        Image.fromarray(np.clip(np.abs(frames[arrival].astype(np.float64) - last) * 8.0, 0, 255).astype(np.uint8)).save(os.path.join(args.out, 'motion_%s_diff.png' % name))
        print('captured', name)

    print(report)
    open(os.path.join(args.out, 'results_motion.md'), 'w').write(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)

    def add_engine(p):
        p.add_argument('--engine', default=os.environ.get('SSDO_EVAL_ENGINE'), required='SSDO_EVAL_ENGINE' not in os.environ,
                       help='binary engine directory (or set SSDO_EVAL_ENGINE)')

    p = sub.add_parser('setup', help='create the project with the box inside the engine directory')
    add_engine(p)
    p.set_defaults(func=cmd_setup)

    p = sub.add_parser('play', help='start the launcher in the box and leave it open')
    add_engine(p)
    p.add_argument('cvars', nargs='*', help='cvar=value')
    p.set_defaults(func=cmd_play)

    p = sub.add_parser('shot', help='capture one frame with the given cvars (options have to come before the cvars)')
    add_engine(p)
    p.add_argument('--name', required=True)
    p.add_argument('--out', default=DEFAULT_OUT)
    p.add_argument('--voxelize-seconds', type=int, default=20)
    p.add_argument('cvars', nargs='*', help='cvar=value')
    p.set_defaults(func=cmd_shot)

    p = sub.add_parser('motion', help='move the camera and compare the frames after it stopped with the settled picture')
    add_engine(p)
    p.add_argument('--out', default=DEFAULT_OUT)
    p.add_argument('--voxelize-seconds', type=int, default=20)
    p.add_argument('--only', nargs='*', help='names of the cases to run')
    p.add_argument('cvars', nargs='*', help='cvar=value applied to every case')
    p.set_defaults(func=cmd_motion)

    args = parser.parse_args()
    args.func(args)


if __name__ == '__main__':
    main()
