# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy", "pillow"]
# ///
"""Measures the occlusion of the voxel GI (SVOGI, e_svoTI_*) against the geometric truth of ssdo_eval.py.

    uv run Tools/SSDOEval/svogi_eval.py setup --engine <engine dir>
    uv run Tools/SSDOEval/svogi_eval.py shot  --engine <engine dir> --name test e_svoDebug=6
    uv run Tools/SSDOEval/svogi_eval.py suite --engine <engine dir>

The project '_svogi_eval' is the box scene of ssdo_eval.py with the boxes marked for static voxelization.
Deploy the binaries first (ssdo_eval.py deploy).
"""

import argparse
import hashlib
import json
import os
import re
import sys
import time

import numpy as np
from PIL import Image

import ssdo_eval

ssdo_eval.PROJECT_NAME = '_svogi_eval'

# Radius of the screen space part (r_ssdoCTRadius), which the hand-over to the voxels happens at
SCREEN_RADIUS = ssdo_eval.RADIUS
ssdo_eval.ENTITY_TEMPLATE = ssdo_eval.ENTITY_TEMPLATE.replace('GIMode="None"', 'GIMode="StaticVoxelization"')
assert 'GIMode="StaticVoxelization"' in ssdo_eval.ENTITY_TEMPLATE

DEFAULT_OUT = os.path.join(ssdo_eval.DEFAULT_OUT, 'svogi')

# Length of the cones and radius of the truth. The voxels are far coarser than the depth buffer, so the radius is
# larger than the one the screen space methods are measured with.
RADIUS = 2.0

ssdo_eval.RADIUS = RADIUS  # For the truth traced by ssdo_eval.py

# Edge length of the smallest octree node, a node holds 16^3 voxels
MIN_NODE_SIZE = 2.0

# The environment preset of the template level has no voxel GI settings, and the engine copies the settings of the
# preset over the cvars while loading. Setting e_svoTI_Apply afterwards activates the voxelization at runtime, and
# whatever is set from then on stays.
SVOGI_CVARS = {
    'e_svoMinNodeSize': MIN_NODE_SIZE,
    'e_svoTI_IntegrationMode': 0,        # Occlusion of the sky light only
    'e_svoTI_ConeMaxLength': RADIUS,
    'e_svoTI_SkyColorMultiplier': 1,
    # In this mode the final cone tracing also adds the sun light bounced off whatever the rays hit (from the
    # reflective shadow map). On a wall above sunlit ground that is more than the sky light, and it is not occlusion.
    'e_svoTI_InjectionMultiplier': 0,
    'e_svoTI_UseTODSkyColor': 0,
    'e_svoTI_DiffuseBias': 0,
    'e_svoTI_DiffuseAmplifier': 1,
    'e_svoTI_SkyLightBottomMultiplier': 1,   # Otherwise every ray pointing downwards counts as blocked
    'e_svoTI_SSDepthTrace': 0,
    'e_svoTI_SSAOAmount': 1,
    'e_svoTI_LowSpecMode': 0,
    'e_svoTI_ResScaleBase': 2,
    'e_svoTI_Apply': 1,
}

# Camera poses. 'far' is the view of ssdo_eval.py, with everything that occludes on screen. 'close' stands between
# the boxes: much of what occludes there is outside the picture or hidden behind something else, which is where
# rays of unknown state matter.
VIEWS = {
    'far': ssdo_eval.CAMERA,
    'close': (510.9, 514.9, ssdo_eval.GROUND + 1.1, -6.0, 0.0, 0.0),
}


def select_view(args):
    ssdo_eval.CAMERA = VIEWS[args.view]
    if args.out is None:
        args.out = DEFAULT_OUT if args.view == 'far' else os.path.join(DEFAULT_OUT, args.view)


BASE_CVARS = {
    'sys_spec': 4,
    'r_ssdoCTVoxelHandoffCarve': 0,
    'r_ssdoDebug': 0,
    'e_svoTI_Active': 0,
}


def shot(engine, name, cvars, out_dir, voxelize_seconds=20, settle_frames=120):
    """Loads the level, switches the voxel GI on, waits for the voxelization and captures one frame."""
    late = dict(SVOGI_CVARS)
    early = dict(BASE_CVARS)
    for key, value in cvars.items():
        (late if key.startswith('e_svo') else early)[key] = value

    def find_captures():
        return [f for f in (os.path.join(d, 'capture.tga') for d in ssdo_eval.capture_dirs(engine)) if os.path.isfile(f)]

    for attempt in range(ssdo_eval.ATTEMPTS):
        for stale in find_captures():
            os.remove(stale)

        lines = ['wait_seconds 12']
        lines += ['%s %s' % item for item in late.items()]
        lines += [
            ssdo_eval.goto(ssdo_eval.CAMERA),
            'wait_seconds %d' % voxelize_seconds,
            ssdo_eval.goto(ssdo_eval.CAMERA),
            'wait_frames %d' % settle_frames,
            'capture_file_format tga',
            'capture_file_name %USER%/ssdo_eval/capture.tga',
            'capture_frame_once 1',
            'capture_frames 1',
            'wait_seconds 1',
            'quit']
        ssdo_eval.launch(engine, name, early, lines)

        if find_captures():
            break
        print('  %s: no capture was written (attempt %d of %d)' % (name, attempt + 1, ssdo_eval.ATTEMPTS))

    if not find_captures():
        sys.exit('%s: no capture was written, see %s' % (name, os.path.join(engine, 'game.log')))

    os.makedirs(out_dir, exist_ok=True)
    png = os.path.join(out_dir, name + '.png')
    Image.fromarray(ssdo_eval.read_capture(find_captures()[0])).save(png)
    return png


# ---------------------------------------------------------------------------------------------------------------------
# Truth

def diffuse_kernel():
    """The directions the voxel GI traces its diffuse rays in, in the tangent space of the surface (z = normal).

    They only cover a cone of 60 degrees around the normal and are not cosine distributed, so the occlusion the voxel
    GI is after differs from the cosine weighted one of ssdo_eval.py even with perfect tracing.
    """
    text = open(os.path.join(ssdo_eval.REPO, 'Engine', 'Shaders', 'HWScripts', 'CryFX', 'CommonSVO.cfi')).read()
    block = re.search(r'kernel_HS_512\[\d+\]\s*=\s*\{(.*?)\};', text, re.S).group(1)
    kernel = np.array([[float(v) for v in m] for m in re.findall(r'float3\(\s*([-\d.e]+)\s*,\s*([-\d.e]+)\s*,\s*([-\d.e]+)\s*\)', block)])
    assert len(kernel) == 512

    # ConeTracePS mirrors the kernel in x and y over four frames
    flips = np.array([[1, 1, 1], [-1, 1, 1], [1, -1, 1], [-1, -1, 1]], dtype=np.float64)
    return (kernel[None] * flips[:, None]).reshape(-1, 3)


def rotation_to_normal(n):
    """GetRotationV0 of Total_Illumination.cfx: the matrix the kernel is multiplied with as a row vector."""
    h = 1.0 / (1.0 + n[2])
    return np.array([[h * n[1] * n[1] + n[2], -h * n[1] * n[0], -n[0]],
                     [-h * n[1] * n[0], h * n[0] * n[0] + n[2], -n[1]],
                     [n[0], n[1], n[2]]])


def trace_kernel(origins, axis, sign, chunk=1024):
    """What the voxel GI would output per origin if its rays hit the geometry exactly.

    The upscale pass of the voxel GI doesn't output the fraction of free rays W itself: with D as the length of the
    summed free directions and g as their angle to the normal, it is W - D * (1 - cos g). Returns that and W.
    """
    box_min, box_max = ssdo_eval.scene_boxes()
    kernel = diffuse_kernel()

    estimate = np.ones(len(origins))
    fraction = np.ones(len(origins))

    for ax in range(3):
        for sg in (-1.0, 1.0):
            selected = np.nonzero((axis == ax) & (sign == sg))[0]
            if not len(selected) or (ax == 2 and sg < 0):
                continue

            normal = np.zeros(3)
            normal[ax] = sg
            direction = (kernel @ rotation_to_normal(normal)).astype(np.float32)
            direction /= np.linalg.norm(direction, axis=1, keepdims=True)
            safe = np.where(np.abs(direction) < 1e-9, np.float32(1e-9), direction)
            inverse = 1.0 / safe

            for start in range(0, len(selected), chunk):
                index = selected[start:start + chunk]
                o = origins[index].astype(np.float32)

                t_ground = (ssdo_eval.GROUND - o[:, None, 2]) * inverse[None, :, 2]
                hit = (direction[None, :, 2] < 0.0) & (t_ground > 0.0) & (t_ground <= RADIUS)

                for b in range(len(box_min)):
                    t1 = (box_min[b].astype(np.float32)[None, None, :] - o[:, None, :]) * inverse[None]
                    t2 = (box_max[b].astype(np.float32)[None, None, :] - o[:, None, :]) * inverse[None]
                    t_near = np.minimum(t1, t2).max(axis=2)
                    t_far = np.maximum(t1, t2).min(axis=2)
                    hit |= (t_far >= np.maximum(t_near, 0.0)) & (t_near <= RADIUS)

                free = ~hit
                w = free.mean(axis=1)
                summed = (free[:, :, None] * direction[None]).mean(axis=1)
                d = np.linalg.norm(summed, axis=1)
                cos_g = np.where(d > 1e-6, (summed @ normal) / np.maximum(d, 1e-6), 1.0)

                fraction[index] = w
                estimate[index] = w - d * (1.0 - np.clip(cos_g, 0.0, 1.0))

    # Scale so that an open surface gives 1, like the engine output is normalized
    open_sum = np.linalg.norm(kernel.mean(axis=0))
    open_value = 1.0 - open_sum * (1.0 - kernel.mean(axis=0)[2] / open_sum)
    return estimate / open_value, fraction


def compute_truths(engine, out_dir):
    """The cosine weighted truth of ssdo_eval.py and the two kernel truths, all with RADIUS. Also the pixels to compare."""
    cosine = ssdo_eval.compute_truth(engine, out_dir)
    position, normal, valid = ssdo_eval.load_geometry(engine, out_dir)

    key = hashlib.sha1(json.dumps([ssdo_eval.SCENE, ssdo_eval.CAMERA, RADIUS, 'kernel 2']).encode()).hexdigest()
    cache = os.path.join(out_dir, 'truth_kernel.npz')
    if os.path.isfile(cache) and str(np.load(cache)['key']) == key:
        data = np.load(cache)
        estimate, fraction = data['estimate'], data['fraction']
    else:
        points = position[valid]
        scene_distance, box_distance = ssdo_eval.distance_to_scene(points)
        n = normal[valid]
        axis = np.abs(n).argmax(axis=1)
        sign = np.sign(n[np.arange(len(n)), axis])

        needs_rays = box_distance < RADIUS + 0.05
        origins = points[needs_rays].copy()
        correction = np.clip(-scene_distance[needs_rays], -0.05, 0.05) + 0.005
        origins[np.arange(len(origins)), axis[needs_rays]] += sign[needs_rays] * correction

        started = time.time()
        e, f = trace_kernel(origins, axis[needs_rays], sign[needs_rays])
        print('traced %d pixels with the kernel of the voxel GI in %.0fs' % (needs_rays.sum(), time.time() - started))

        e_valid, f_valid = np.ones(len(points)), np.ones(len(points))
        e_valid[needs_rays], f_valid[needs_rays] = e, f
        estimate, fraction = np.ones(cosine.shape), np.ones(cosine.shape)
        estimate[valid], fraction[valid] = e_valid, f_valid
        np.savez_compressed(cache, key=key, estimate=estimate, fraction=fraction)
        Image.fromarray((np.clip(estimate, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)).save(os.path.join(out_dir, 'truth_kernel.png'))

    # The voxels only exist around the camera, and far away the octree switches to coarser levels
    near = valid & (np.linalg.norm(position - np.array(ssdo_eval.CAMERA[0:3]), axis=2) < 14.0)
    box_distance = np.full(cosine.shape, 1e9)
    box_distance[valid] = ssdo_eval.distance_to_scene(position[valid])[1]
    return {'cosine': cosine, 'kernel': estimate, 'fraction': fraction}, near, box_distance


def metrics(truth, image, mask):
    error = (image - truth)[mask]
    occluded = (truth < 0.95)[mask]
    return {
        'mse': float(np.mean(error ** 2)),
        'bias': float(np.mean(error)),
        'rmse_occ': float(np.sqrt(np.mean(error[occluded] ** 2))),
        'bias_occ': float(np.mean(error[occluded])),
    }


def format_rows(rows):
    lines = ['| case | MSE x1e4 | bias | RMSE (occluded) | bias (occluded) |', '|---|---|---|---|---|']
    for name, m in rows:
        lines.append('| %s | %.2f | %+.4f | %.4f | %+.4f |' % (name, m['mse'] * 1e4, m['bias'], m['rmse_occ'], m['bias_occ']))
    return '\n'.join(lines)


# r_ssdoDebug 11 is the output of the voxel GI at half the brightness: it exceeds 1 where the estimate overshoots,
# which a capture of the output itself would clip
HANDOFF = {'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, 'r_ssdoDebug': 11}

CASES = [
    ('svogi', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 0}),
    ('svogi_handoff3', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 1}),
    ('svogi_handoff2', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 2}),
    # What the camera sees as empty overrides the voxels
    ('svogi_carve', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 0, 'r_ssdoCTVoxelHandoffCarve': 1}),
    ('svogi_handoff3_carve', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 1, 'r_ssdoCTVoxelHandoffCarve': 1}),
    ('svogi_handoff2_carve', {**HANDOFF, 'r_ssdoCTVoxelHandoff': 2, 'r_ssdoCTVoxelHandoffCarve': 1}),
]


def cmd_suite(args):
    select_view(args)
    engine, out = args.engine, args.out
    os.makedirs(out, exist_ok=True)
    extra = ssdo_eval.parse_cvars(args.cvars)

    srgb = ssdo_eval.calibrate(engine, out)
    truths, near, box_distance = compute_truths(engine, out)

    # Far from every box all rays are free: the level the engine output has there is its value for "unoccluded"
    open_area = near & (box_distance > RADIUS + 1.0)

    images = {}
    for name, cvars in CASES:
        if args.only and name not in args.only:
            continue
        merged = dict(cvars)
        merged.update(extra)
        raw = ssdo_eval.load_visibility(shot(engine, name, merged, out, args.voxelize_seconds), srgb)
        level = float(np.median(raw[open_area]))
        images[name] = np.clip(raw / level, 0.0, 2.0)
        print('captured %s, unoccluded level %.3f' % (name, level))

    # What the engine does today with both switched on: the screen space occlusion is multiplied on top of the voxels
    if 'svogi' in images and not args.only:
        ctdo = ssdo_eval.load_visibility(ssdo_eval.run_case(engine, 'ctdo_alone', {'sys_spec': 4, 'r_ssdoMethod': 2, 'r_ssdoCTQuality': 2, 'r_ssdoDebug': 1, 'e_svoTI_Active': 0}, out, 90), srgb)
        images['svogi x ctdo'] = images['svogi'] * ctdo
        images['ctdo alone (%g m)' % SCREEN_RADIUS] = ctdo

    report = ''
    for truth_name, title in (('kernel', 'the output of the voxel GI with exact rays (its own kernel and weighting)'),
                              ('cosine', 'the cosine weighted visibility')):
        rows = [(name, metrics(truths[truth_name], image, near)) for name, image in images.items()]
        report += '\nAgainst %s, radius %g m, within 14 m of the camera:\n\n%s\n' % (title, RADIUS, format_rows(rows))

    for name, image in images.items():
        Image.fromarray((np.clip(image, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)).save(os.path.join(out, 'normalized_' + name.split(' (')[0].replace(' ', '_') + '.png'))

    print(report)
    open(os.path.join(out, 'results.md'), 'w').write(report)


# ---------------------------------------------------------------------------------------------------------------------
# What the depth buffer can know about the blocked rays

def nearest_hit(origins, directions, max_distance):
    """Distance to the first hit of the scene for rays (n, 3) + (n, 3), inf where there is none within max_distance."""
    box_min, box_max = ssdo_eval.scene_boxes()
    o = origins.astype(np.float64)
    d = directions.astype(np.float64)
    inverse = 1.0 / np.where(np.abs(d) < 1e-9, 1e-9, d)

    t_ground = (ssdo_eval.GROUND - o[:, 2]) * inverse[:, 2]
    nearest = np.where((d[:, 2] < 0.0) & (t_ground > 0.0), t_ground, np.inf)

    for b in range(len(box_min)):
        t1 = (box_min[b][None] - o) * inverse
        t2 = (box_max[b][None] - o) * inverse
        t_near = np.minimum(t1, t2).max(axis=1)
        t_far = np.maximum(t1, t2).min(axis=1)
        hit = (t_far >= np.maximum(t_near, 0.0))
        nearest = np.where(hit, np.minimum(nearest, np.maximum(t_near, 0.0)), nearest)

    return np.where(nearest <= max_distance, nearest, np.inf)


def cmd_split(args):
    """Of the rays blocked within the radius of the ray masks: where is the surface that blocks them, as seen from the
    camera? On screen, outside of the picture (by how much), or hidden behind something else. Only the first kind can
    be found in the depth buffer; a wider or panoramic depth buffer adds the second, nothing but the voxels the third.
    """
    select_view(args)
    engine, out = args.engine, args.out
    os.makedirs(out, exist_ok=True)

    position, normal, valid = ssdo_eval.load_geometry(engine, out)
    camera = np.array(ssdo_eval.CAMERA[0:3])
    near = valid & (np.linalg.norm(position - camera, axis=2) < 14.0)
    focal, residual = ssdo_eval.fit_focal_length(position, near)
    print('camera model: focal length %.1f pixels, residual %.2f pixels RMS' % (focal, residual))

    step = args.step
    grid = np.zeros_like(near)
    grid[step // 2::step, step // 2::step] = True
    selected = near & grid

    points = position[selected]
    scene_distance, box_distance = ssdo_eval.distance_to_scene(points)
    n = normal[selected]
    axis = np.abs(n).argmax(axis=1)
    sign = np.sign(n[np.arange(len(n)), axis])

    keep = box_distance < SCREEN_RADIUS + 0.05
    points, axis, sign, scene_distance = points[keep], axis[keep], sign[keep], scene_distance[keep]
    points = points.copy()
    points[np.arange(len(points)), axis] += sign * (np.clip(-scene_distance, -0.05, 0.05) + 0.005)

    # Cosine distributed rays, the same set rotated per pixel
    rng = np.random.default_rng(1)
    ray_count = args.rays
    u = (np.arange(ray_count) + 0.5) / ray_count
    radius = np.sqrt(u)
    angle = np.arange(ray_count) * 2.39996322973
    m = len(points)
    phi = angle[None, :] + rng.random(m)[:, None] * 2.0 * np.pi
    local = np.stack([radius[None] * np.cos(phi), radius[None] * np.sin(phi), np.broadcast_to(np.sqrt(1.0 - u)[None], phi.shape)], axis=-1)

    direction = np.empty((m, ray_count, 3))
    rows = np.arange(m)
    direction[rows, :, axis] = local[:, :, 2] * sign[:, None]
    direction[rows, :, (axis + 1) % 3] = local[:, :, 0]
    direction[rows, :, (axis + 2) % 3] = local[:, :, 1]

    origins = np.repeat(points, ray_count, axis=0)
    directions = direction.reshape(-1, 3)
    t = nearest_hit(origins, directions, SCREEN_RADIUS)
    blocked = np.isfinite(t)
    hits = origins[blocked] + directions[blocked] * t[blocked, None]

    # Does the camera see the hit point? A ray from the camera has to arrive there.
    to_hit = hits - camera[None]
    distance = np.linalg.norm(to_hit, axis=1)
    first = nearest_hit(np.broadcast_to(camera, hits.shape), to_hit / distance[:, None], 1e9)
    seen = first > distance - 0.02

    # How far outside of the picture: 1 is the edge, as a factor on the tangent of the half angle of view
    x, y, depth = ssdo_eval.project(hits, ssdo_eval.CAMERA, focal)
    with np.errstate(divide='ignore', invalid='ignore'):
        extent = np.maximum(np.abs(x - ssdo_eval.WIDTH * 0.5) / (ssdo_eval.WIDTH * 0.5), np.abs(y - ssdo_eval.HEIGHT * 0.5) / (ssdo_eval.HEIGHT * 0.5))
    extent = np.where(depth > 1e-3, extent, np.inf)

    total = float(blocked.sum())
    rows_out = [('on screen, found by the depth buffer', seen & (extent <= 1.0))]
    previous = 1.0
    for band in (1.25, 1.5, 2.0):
        rows_out.append(('outside, within %g x the picture' % band, seen & (extent > previous) & (extent <= band)))
        previous = band
    rows_out.append(('outside, further (panorama only)', seen & (extent > previous)))
    rows_out.append(('hidden behind another surface, inside the picture', ~seen & (extent <= 1.0)))
    rows_out.append(('hidden behind another surface, outside', ~seen & (extent > 1.0)))

    report = '\nView \'%s\': %d pixels within %g m of a box, %d rays each of %g m. %.1f%% of the rays are blocked. Of those, the blocking surface is:\n\n' % (
        args.view, m, SCREEN_RADIUS + 0.05, ray_count, SCREEN_RADIUS, 100.0 * total / len(t))
    report += '| where | share of the blocked rays |\n|---|---|\n'
    for name, mask in rows_out:
        report += '| %s | %.1f%% |\n' % (name, 100.0 * mask.sum() / total)

    print(report)
    open(os.path.join(out, 'results_split.md'), 'w').write(report)


def cmd_setup(args):
    ssdo_eval.cmd_setup(args)


def cmd_shot(args):
    select_view(args)
    print(shot(args.engine, args.name, ssdo_eval.parse_cvars(args.cvars), args.out, args.voxelize_seconds))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)

    def add_engine(p):
        p.add_argument('--engine', default=os.environ.get('SSDO_EVAL_ENGINE'), required='SSDO_EVAL_ENGINE' not in os.environ,
                       help='binary engine directory (or set SSDO_EVAL_ENGINE)')

    p = sub.add_parser('setup', help='create the test project inside the engine directory')
    add_engine(p)
    p.set_defaults(func=cmd_setup)

    p = sub.add_parser('shot', help='capture one frame with the given cvars (options have to come before the cvars)')
    add_engine(p)
    p.add_argument('--name', required=True)
    p.add_argument('--out', default=None)
    p.add_argument('--view', choices=sorted(VIEWS), default='far')
    p.add_argument('--voxelize-seconds', type=int, default=20)
    p.add_argument('cvars', nargs='*', help='cvar=value')
    p.set_defaults(func=cmd_shot)

    p = sub.add_parser('suite', help='compute the truth, capture the voxel GI with and without the hand-over and print the errors')
    add_engine(p)
    p.add_argument('--out', default=None)
    p.add_argument('--view', choices=sorted(VIEWS), default='far')
    p.add_argument('--voxelize-seconds', type=int, default=20)
    p.add_argument('--only', nargs='*', help='names of the cases to run')
    p.add_argument('cvars', nargs='*', help='cvar=value applied to every case')
    p.set_defaults(func=cmd_suite)

    p = sub.add_parser('split', help='where the surfaces blocking the rays are: on screen, outside of the picture or hidden')
    add_engine(p)
    p.add_argument('--out', default=None)
    p.add_argument('--view', choices=sorted(VIEWS), default='far')
    p.add_argument('--step', type=int, default=3, help='every n-th pixel in both directions')
    p.add_argument('--rays', type=int, default=64)
    p.set_defaults(func=cmd_split)

    args = parser.parse_args()
    args.func(args)


if __name__ == '__main__':
    main()
