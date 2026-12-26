"""texpack verify (story 5.8; the redraw's checks since 9.4): a pack against MATERIALS.md and the
originals.

Per texture: the files exist and are named in lowercase; the albedo is four times the original
in the original's aspect ratio (and a multiple of 4, for BC compression); alpha holes are kept
(coverage kinds are 0 or 255 only, within 2 % of the original's holes; a translucent skin's mean
opacity and shape); the normal map's vectors have unit length and point out of the surface; the
.mat has only keys MATERIALS.md knows and the class's kind.
5.8's upscale: the albedo's mean luminance at the class's albedo_ratio (a note), the _orm's R is
255, G inside the class's roughness range, B the class's metallic.
The redraw (redraw.py, 9.4): per material of the texture's regions (materials.py) the roughness
inside its range where the albedo isn't near black, roughness 1 and the occlusion low where it
is (reimagine and layout), the metallic, the brightness against the original's there times its
ratio (a note); the seam where the original tiles; 9.1's numbers as notes beyond the pilot's
ranges (the light left in, the color drift, the layout kept); a set's shared texels identical
in every map, a copy's files its source's. Since 9.5: liquids and lava fail too where their
shapes moved, and a liquid's caustic pattern (6.16) against the original's is a note.
"""
import json
import os

import numpy as np
from PIL import Image

import labels
import materials
import pipeline
from imaging import _blur

MAT_KEYS = {'kind', 'roughness', 'metallic', 'bump', 'specular', 'emissive'}
# 9.1's numbers (DECISIONS M49, M71): a note beyond these
LIGHT_LEFT = 0.15           # the directional fit's correlation after the light is taken out (the pilot's at most 0.12)
DRIFT = 0.012               # the broad colors' Oklab distance (the pilot's 0.001-0.011; lava 0.027)
LAYOUT = {'reimagine': 0.5, 'layout': 0.4, 'faithful': 0.6, 'painting': 0.6, 'glass': 0.4, 'liquid': 0.8, 'lava': 0.8}
SHAPES = 0.3                # a layout or faithful texture under this has lost its shapes: a failure (9.4's mtex464,
                            # drawn as a slab with a margin, 0.03; the pilot's layout and faithful ones 0.5-0.9)
SHAPE_TIERS = ('layout', 'faithful', 'painting', 'liquid', 'lava')     # liquids and lava since 9.5: the warp moves their
                            # pattern and 6.16's caustic projects it (DECISIONS X29)
REDRAWN = ('a seam', 'the shapes moved')    # what another seed may fix (texpack.py reseed)
# 6.16's caustic (X29): a liquid's 8-bit brightness (Rec. 601's weights, as the shader's) over its
# mean, stretched around 1 by r_water_caustics (3) and capped at CAUSTIC_MAX (8)
CAUSTIC_STRETCH, CAUSTIC_MAX = 3.0, 8.0
CORE = 3                    # a texel is its material's for the checks this far (px) inside its texels (the run's guided
                            # filter softens an edge by half a texel)
# a skin's (9.6, DECISIONS M90-): its seams' step against the step between neighbours inside its pieces
# (the spike: 1-5 as drawn, 0.15-0.6 blended), the angle between the two sides' normal-map tilts there
# (12-50 degrees drawn, 2-7 blended)
SKIN_SEAM = 1.0
SKIN_NORMAL_SEAM = 10.0
# the paint lost under black (skins.lost_paint): the first full run's broken skins 7-47 %, the
# good ones under 5.5 %); and a skin's layout, under which it is
# another picture (the broken ones that lost no paint 0.15; noise reads about 0.25)
SKIN_LOST = 0.06
# faces left black over Raven's paint (skins.black_over, in his texels): the acid orb's four 1,900 of 73,600
SKIN_BLACK = 100
# the original's texels a run put back (its state's `put_back`), a note over this: the drawing lost
# that much, and what it drew elsewhere may be off too (the war rider's helmet on a bare leg)
SKIN_PUT_BACK = 500
SKIN_SHAPES = 0.2
SKIN_PLAIN = 0.2


def _load(path):
    return np.asarray(Image.open(path))


def _common(ex, pack, entry, res, errs):
    """The checks every pack's texture takes; returns (orig_rgb, orig_a, albedo rgb, alpha, base)
    or None without an albedo."""
    base = os.path.join(pack, 'textures', entry.stem)
    if entry.stem != entry.stem.lower():
        errs.append('name not lowercase')
    if not os.path.exists(base + '.png'):
        errs.append('no albedo')
        return None
    orig_rgb, orig_a = pipeline.read_png(os.path.join(ex, entry.file))
    h, w = orig_rgb.shape[:2]
    a = _load(base + '.png')
    if a.shape[0] != 4 * h or a.shape[1] != 4 * w:
        errs.append(f'albedo {a.shape[1]}x{a.shape[0]}, expected {4 * w}x{4 * h}')
    if a.shape[0] % 4 or a.shape[1] % 4:
        errs.append('size not a multiple of 4')
    rgb = a[..., :3]
    alpha = a[..., 3] if a.ndim == 3 and a.shape[2] == 4 else None
    if orig_a is not None and alpha is None:
        errs.append('the original has alpha, the albedo has none')
    if orig_a is not None and alpha is not None:
        if entry.alpha == 'coverage' and not np.isin(alpha, (0, 255)).all():
            errs.append('coverage alpha has values between 0 and 255')
        if entry.alpha == 'translucent':
            # opacity, not holes: a smooth edge between 84 and 255 moves texels across 128
            d = abs(float(alpha.mean()) - float(orig_a.mean())) / 255
            if d > 0.01:
                errs.append(f'mean opacity differs by {d * 100:.1f} % of full')
            # and the shape: the original's alpha stretched to the albedo's size, texel for texel
            ref = np.asarray(Image.fromarray(orig_a).resize((alpha.shape[1], alpha.shape[0]), Image.BICUBIC)).astype(float)
            e = float(np.abs(alpha.astype(float) - ref).mean()) / 255
            if e > 0.02:
                errs.append(f'alpha shape differs from the original by {e * 100:.1f} % of full')
        else:
            d = abs(float((alpha < 128).mean()) - float((orig_a < 128).mean()))
            if d > 0.02:
                errs.append(f'hole area differs by {d * 100:.1f} %')
    return orig_rgb, orig_a, rgb, alpha, base


def _normal(base, shape, errs):
    n = _load(base + '_n.png').astype(np.float64) / 255 * 2 - 1
    if n.shape[:2] != shape:
        errs.append('normal map size differs')
    ln_ = np.sqrt((n ** 2).sum(axis=2))
    if abs(float(ln_.mean()) - 1.0) > 0.03:
        errs.append(f'normal vectors average length {ln_.mean():.3f}')
    if float(n[..., 2].mean()) <= 0:
        errs.append('normals point into the surface')
    return n


def _mat(base, p, errs):
    if os.path.exists(base + '.mat'):
        for ln in open(base + '.mat', encoding='utf-8'):
            ln = ln.split('#')[0].strip()
            if ln and ln.split()[0] not in MAT_KEYS:
                errs.append(f'.mat key {ln.split()[0]}')
    if p['kind'] != 'regular':
        mat = base + '.mat'
        text = open(mat, encoding='utf-8').read() if os.path.exists(mat) else ''
        if f"kind {p['kind']}" not in text:
            errs.append(f"the class's kind {p['kind']} is not in the .mat")


def check(ex, pack, entry, res):
    """5.8's upscale (and the classes' skins, fx and sprites)."""
    errs, notes = [], []
    p = res.params
    got = _common(ex, pack, entry, res, errs)
    if got is None:
        return errs, notes
    orig_rgb, orig_a, rgb, alpha, base = got
    lo = pipeline.mean_linear_luminance(orig_rgb, orig_a)
    ln = pipeline.mean_linear_luminance(rgb, alpha)
    ratio = ln / lo if lo > 0 else 0
    if abs(ratio - p['albedo_ratio']) > 0.05 * p['albedo_ratio']:
        notes.append(f'luminance x{ratio:.2f} of the original (class {p["albedo_ratio"]:g}; highlights clipped?)')
    want_maps = p['maps'] and p['mode'] in ('diffuse', 'skin')
    if want_maps:
        for suf in ('_n.png', '_orm.png'):
            if not os.path.exists(base + suf):
                errs.append('missing ' + suf)
        if os.path.exists(base + '_n.png'):
            _normal(base, rgb.shape[:2], errs)
        if os.path.exists(base + '_orm.png'):
            o = _load(base + '_orm.png')
            if not (o[..., 0] == 255).all():
                errs.append('_orm R is not 255')
            g = o[..., 1] / 255.0
            if g.min() < p['rough_min'] - 0.01 or g.max() > p['rough_max'] + 0.01:
                errs.append(f'roughness {g.min():.2f}..{g.max():.2f} outside {p["rough_min"]:g}..{p["rough_max"]:g}')
            want = 255 if p['metallic'] >= 0.5 else 0
            if not (o[..., 2] == want).all():
                errs.append(f'_orm B is not {want}')
    elif any(os.path.exists(base + s) for s in ('_n.png', '_orm.png')):
        errs.append('maps written for a class without maps')
    if p['mode'] in ('diffuse', 'skin'):
        _mat(base, p, errs)
    return errs, notes


def check_redraw(ex, pack, entry, res, palette, tab, own=None, repeats=None, picture=None, atlas=None):
    """The redraw's (redraw.py, 9.4). own: the texels (1x) the texture drew itself, where a set's
    member took no other member's drawing (groups.sources): its materials are checked there only,
    as the texels it shares came with their source's maps (groups_check holds them to them).
    picture: a whole's piece's region of the picture's original, what it was drawn as (where
    pieces overlap another piece's, M86). atlas: a skin's model (skins.Atlas, 9.6): the checks
    inside its pieces, against its original as the run corrected it (`mirror=`), and skin_checks."""
    import redraw
    errs, notes = [], []
    p, tier = res.params, res.tier
    got = _common(ex, pack, entry, res, errs)
    if got is None:
        return errs, notes
    orig_rgb, orig_a, rgb, alpha, base = got
    if picture is not None:
        orig_rgb, orig_a = picture[..., :3], (picture[..., 3] if picture.shape[-1] == 4 else None)
    h4, w4 = rgb.shape[:2]
    if (h4, w4) != (4 * orig_rgb.shape[0], 4 * orig_rgb.shape[1]):
        return errs, notes          # _common reported the size; the maps can't be compared texel by texel
    maps = p['maps'] and tier not in redraw.AS_DRAWN
    wrap = atlas is None
    inside = None
    if atlas is not None:
        import skins
        raven = orig_rgb
        if p.get('mirror'):
            orig_rgb = skins.original(atlas, orig_rgb, orig_a, p['mirror'])
        inside = atlas.mask(1) & ((orig_a > 0) if orig_a is not None else True)
        orig_a = np.where(inside, 255, 0).astype(np.uint8)      # the run's statistics: the pieces only
    idx, names, values = materials.texel_materials(orig_rgb, orig_a, palette, res.regions, p, tab)
    if atlas is not None:
        idx, names, values = materials.piece_materials(idx, names, values, atlas.ids(1), p.get('pieces'), tab, entry.stem, len(atlas.islands),
                                                       None if palette is None else labels.texel_ramps(orig_rgb, palette))
    # the run's weights followed its drawing's edges (the guided filter on the model's image):
    # the albedo's are the nearest the pack has
    W = materials.weights(idx, len(values), 4, wrap, guide=(rgb.astype(np.float64) @ pipeline.LUM) / 255.0)
    mine = np.ones((h4, w4)) if own is None else np.kron(own.astype(np.float64), np.ones((4, 4)))
    op = (alpha > 0) if alpha is not None else np.ones((h4, w4), bool)
    if inside is not None:
        in4 = atlas.mask(4)
        op = op & in4
        mine = mine * in4
        own = (own if own is not None else np.ones(inside.shape, bool))[inside]     # what "all its own" means below
    core = [_blur(((W[i] >= 0.999) & (mine > 0)).astype(np.float64), CORE, wrap) >= 0.999 for i in range(len(values))]
    # the brightness per material: a note, as 5.8's (the contrast curve clips the brightest texels)
    target, whole = materials.targets(orig_rgb, orig_a, idx, values if atlas is None else materials.skin_values(values))
    y = (rgb.astype(np.float64) / 255.0) ** pipeline.GAMMA @ pipeline.LUM
    ratio = float(y[op].mean()) / max(whole, 1e-9)
    if abs(ratio - 1) > 0.05:
        notes.append(f'luminance x{ratio:.2f} of the target (the original\'s times its materials\' ratios)')
    for i, t in enumerate(target):
        # the run matched each material's mean weighted by its weights, soft edges and all (a
        # material's cores are lighter than its dark outlines): the same here; a set's member is
        # balanced as a whole (redraw's _rebalance), so only where it drew everything itself
        w = W[i] * op
        if t is not None and (own is None or own.all()) and w.sum() > 64:
            r = float((w * y).sum() / w.sum()) / t
            if abs(r - 1) > 0.15:
                notes.append(f'{names[i]}: luminance x{r:.2f} of its target')
    if maps:
        for suf in ('_n.png', '_orm.png'):
            if not os.path.exists(base + suf):
                errs.append('missing ' + suf)
        normal = _normal(base, (h4, w4), errs) if os.path.exists(base + '_n.png') else None
        if os.path.exists(base + '_orm.png'):
            o = _load(base + '_orm.png').astype(np.float64) / 255.0
            surf = materials.surface(rgb, W, op) if tier in materials.CAVITY_TIERS else np.ones((h4, w4))
            gap = (surf <= 0.0) & op & (_blur(mine, CORE, wrap) >= 0.999)
            # a set's member: its cavities were found against its whole drawing's medians, which its
            # shared texels no longer show; checked where it drew nearly all itself. A whole's piece:
            # against the picture's (9.5: Tulku's door, 0 % of the picture's wood out of its
            # roughness range, 17-20 % of two pieces' measured alone), so neither check
            whole_piece = picture is not None
            if gap.sum() > 16 and (own is None or own.mean() >= 0.9) and not whole_piece:
                if float((o[..., 1][gap] >= 0.98).mean()) < 0.9:
                    errs.append(f'near-black cavities not at roughness 1 ({float((o[..., 1][gap] >= 0.98).mean()) * 100:.0f} %)')
                if float((o[..., 0][gap] <= 0.05).mean()) < 0.9:
                    errs.append(f'near-black cavities not occluded ({float((o[..., 0][gap] <= 0.05).mean()) * 100:.0f} %)')
            if float(o[..., 0][op].mean()) < 0.5:
                notes.append(f'occlusion mean {float(o[..., 0][op].mean()):.2f}')
            for i, v in enumerate(values):
                sel = core[i] & op & (surf >= 1.0)
                if sel.sum() < 64:
                    continue
                g = o[..., 1][sel]
                out = float(((g < v['rough_min'] - 0.02) | (g > v['rough_max'] + 0.02)).mean())
                if out > 0.05 and not whole_piece:
                    errs.append(f"{names[i]}: roughness outside {v['rough_min']:g}..{v['rough_max']:g} in {out * 100:.0f} % of its texels")
                b = o[..., 2][core[i]]
                off = float((np.abs(b - v['metallic']) > 0.05).mean())
                if off > 0.05:
                    errs.append(f"{names[i]}: metallic not {v['metallic']:g} in {off * 100:.0f} % of its texels")
        if normal is not None:
            _, light, _ = redraw.shading_fit(rgb, ((normal + 1) * 127.5).astype(np.uint8), max(4, min(h4, w4) // 12),
                                             op if alpha is not None or inside is not None else None, wrap)
            if light > LIGHT_LEFT:
                notes.append(f'light from a side left in: {light:.2f}')
    elif any(os.path.exists(base + s) for s in ('_n.png', '_orm.png')):
        errs.append('maps written for a class without maps')
    _mat(base, p, errs)
    axes = 'y' if p.get('tile') == 'y' else 'xy'        # a strip that repeats only top to bottom: that seam (M89)
    seam0, seam = redraw.seam_score(orig_rgb, axes), redraw.seam_score(rgb, axes)
    # a picture that doesn't repeat (`tile=0`, a crop, a whole's piece: groups.Plan.repeats) has no seam (9.5)
    if (p.get('tile', 1) != 0 if repeats is None else repeats) and atlas is None and seam0 <= 2.0 and seam > max(2.0, 2 * seam0):
        errs.append(f'a seam: {seam:.2f} against the original\'s {seam0:.2f}')
    bled = (pipeline.bleed(orig_rgb, orig_a, pipeline.margin_for(*orig_rgb.shape[1::-1])) if atlas is None
            else skins.gutter(orig_rgb, inside))
    drift = redraw.color_drift(bled, rgb)
    layout = redraw.layout_kept(bled, rgb, materials.ratio_map(orig_rgb, idx, values), inside)
    if drift > DRIFT:
        notes.append(f'color drift {drift:.4f}')
    if flat(orig_rgb, orig_a) or (atlas is not None and plain(orig_rgb, inside)):
        pass
    elif tier in SHAPE_TIERS and layout < SHAPES:
        errs.append(f'the shapes moved: layout kept {layout:.2f}')
    elif atlas is not None and layout < SKIN_SHAPES:
        errs.append(f'another picture: layout kept {layout:.2f}')
    elif layout < LAYOUT.get(tier, 0.5):
        notes.append(f'layout kept {layout:.2f}')
    if tier == 'liquid':
        notes += caustic_notes(orig_rgb, rgb)
    if atlas is not None:
        import skins
        lost = skins.lost_paint(bled, rgb, inside, 4)
        if lost > SKIN_LOST:
            errs.append(f'paint lost: {lost:.0%} of the pieces black where the original isn\'t')
        gone = int(skins.black_over(bled, rgb, inside, 4).sum())
        if gone > SKIN_BLACK:
            errs.append(f'{gone} of the original\'s texels black where it has paint')
        skin_checks(base, p, atlas, orig_rgb, raven, inside, rgb, palette, errs, notes, bled, materials.fill_holes(idx, False), entry.stem)
    return errs, notes


def skin_checks(base, p, atlas, orig_rgb, raven, inside, rgb, palette, errs, notes, filled=None, mat=None, stem=''):
    """A skin's own (9.6): its seams pulled together (the albedo's step across them against the
    step inside its pieces, the normal map's tilts), the gutter (every texel outside its pieces its
    nearest piece texel's, in every map), its mirror pieces alike where its row mirrors, the `_e`
    and the .mat's emission where its glowing texels have one (`glow=`), a note per piece whose
    shapes moved. filled, mat: the original with its gutter filled and its materials (1x): the seams
    are measured where Raven's paint and the material go on across them (skins.agreement)."""
    import redraw
    import skins
    in4 = atlas.mask(4)
    step = skins.seam_steps(rgb, atlas, 4, orig=filled, mat=mat) / max(skins.inner_step(rgb, in4), 1e-9)
    if atlas.seams() and step > SKIN_SEAM:
        # Raven's own paint may break at a seam (the escargolon's head, 4.1): only a note under his
        big = np.asarray(Image.fromarray(filled).resize(rgb.shape[1::-1], Image.BICUBIC))
        own = skins.seam_steps(big, atlas, 4, orig=filled, mat=mat) / max(skins.inner_step(big, in4), 1e-9)
        what = f'seams: a step of {step:.2f} across them against the step inside its pieces (at most {SKIN_SEAM:g}; the original\'s {own:.2f})'
        (errs if seam_fails(step, own) else notes).append(what)
    maps = {suf: _load(base + suf) for suf in ('.png', '_n.png', '_orm.png', '_e.png') if os.path.exists(base + suf)}
    if '_n.png' in maps and atlas.seams():
        ang = skins.seam_steps(maps['_n.png'], atlas, 4, normal=True, orig=filled, mat=mat)
        if ang > SKIN_NORMAL_SEAM:
            errs.append(f'seams: the normal map\'s two sides {ang:.1f} degrees apart (at most {SKIN_NORMAL_SEAM:g})')
    for suf, im in maps.items():
        c = im[..., :3] if im.ndim == 3 and im.shape[-1] == 4 else im
        if not np.array_equal(skins.gutter(c, in4), c):
            errs.append(f'{suf}: the texels outside the pieces are not their nearest piece texel\'s (the gutter)')
    if p.get('mirror') and atlas.mirrors():
        m, n = atlas.mirror(rgb, p['mirror'], 4)
        if n:
            d = float(np.abs(m.astype(np.float64) - rgb.astype(np.float64)).max(axis=-1)[in4].mean())
            if d > 2.0:
                notes.append(f'mirror={p["mirror"]}: its mirror pieces differ by {d:.1f} of 255 on average')
    special, _ = redraw.skin_special(raven, inside, atlas.mask(1), palette, p.get('eyes'), stem)
    glowing = special is not None and float(p.get('glow', redraw.GLOW)) > 0
    mat = open(base + '.mat', encoding='utf-8').read() if os.path.exists(base + '.mat') else ''
    if glowing and ('_e.png' not in maps or 'emissive' not in mat):
        errs.append('glowing texels without an _e and the .mat\'s emissive')
    if not glowing and ('_e.png' in maps or 'emissive' in mat):
        errs.append('an _e or an emissive where nothing glows')
    low = [i for i, v in sorted(skins.piece_layout(orig_rgb, rgb, atlas.ids(1), 4).items()) if v < skins.PIECE_LOW]
    if low:
        notes.append(f'pieces whose shapes moved (layout kept under {skins.PIECE_LOW:g}): {", ".join(map(str, low))}')


def flat(orig_rgb, orig_a=None):
    """An original without detail (a flat color) has no layout to keep: layout_kept is about 0
    there, and no shapes can move."""
    import redraw
    bled = pipeline.bleed(orig_rgb, orig_a, pipeline.margin_for(*orig_rgb.shape[1::-1]))
    y0 = redraw._lin(bled) @ pipeline.LUM
    return float(redraw._highpass(y0, max(2, min(y0.shape) // 8)).std()) < 0.01 * max(float(y0.mean()), 1e-6)


def seam_fails(step, own):
    """Whether a skin's step across its seams fails: over SKIN_SEAM, and not well under Raven's own."""
    return step > SKIN_SEAM and step > 0.75 * own


def plain(orig_rgb, inside):
    """A skin whose pieces are nearly one color (Death's bone shards, a spread under a fifth of
    their mean): what little is there is dither, and its layout reads noise."""
    v = ((orig_rgb[..., :3].astype(np.float64) / 255.0) ** pipeline.GAMMA @ pipeline.LUM)[inside]
    return v.size == 0 or float(v.std()) < SKIN_PLAIN * max(float(v.mean()), 1e-6)


def caustic(rgb):
    """A liquid's caustic pattern as 6.16 reads it (X29): (the spread between its 10th and 90th
    percentile, its 99th percentile), the 8-bit brightness over its mean."""
    y = rgb[..., :3].astype(np.float64) @ np.array([0.299, 0.587, 0.114])
    c = y / max(float(y.mean()), 1e-6)
    p10, p90, p99 = np.percentile(c, (10, 90, 99))
    return float(p90 - p10), float(p99)


def caustic_notes(orig_rgb, rgb):
    """Notes where the redraw's caustic differs from the original's: less of it (under 0.7 of the
    original's spread: the light through the surface shows little), more (over 1.5), or glints a
    hundredth of the texture at the cap that the original doesn't reach (r_water_caustics 3)."""
    (s0, q0), (s1, q1) = caustic(orig_rgb), caustic(rgb)
    out = []
    if s1 < 0.7 * s0 or s1 > 1.5 * s0:
        out.append(f'caustic spread {s1:.2f} against the original\'s {s0:.2f}')
    cap = 1 + (CAUSTIC_MAX - 1) / CAUSTIC_STRETCH
    if q1 > cap >= q0:
        out.append(f'caustic glints at the cap: 99th percentile {q1:.2f} of the mean (cap {cap:.2f} at r_water_caustics 3)')
    return out


def _bytes(path):
    with open(path, 'rb') as f:
        return f.read()


def groups_check(pack, plan, stems, orig, palette=None):
    """A set's shared texels identical in every map (less the feather at their edges), a copy's files
    its source's, a join's texels its neighbour's (9.5). Returns {stem: [errors]}."""
    import groups
    import redraw
    out = {}
    done = set()
    # a join: the texels it takes are its neighbour's files (rebalanced or renormalized nowhere inside)
    for s in stems:
        r = plan.rep.get(s)
        if r not in getattr(plan, 'join', {}) or palette is None:
            continue
        g = plan.group[r]
        joins = redraw.plan_joins(plan, g, orig, palette)
        wrap = groups.tiles(plan.res, g)
        t = plan.join[r][0]
        src = groups.sources(g, orig, g.index(r), wrap, joins)
        inner = groups.feather(src == len(g) + groups._joined(joins).index(t), 4, wrap) >= 1.0
        if not inner.any():
            out.setdefault(s, []).append(f'joins {t} but takes none of its texels')
            continue
        for suf in ('.png', '_n.png', '_orm.png'):
            a, b = (os.path.join(pack, 'textures', x + suf) for x in (s, t))
            if os.path.exists(a) and os.path.exists(b):
                ia = _load(a)
                if not (ia[inner] == groups.fit(_load(b), ia.shape)[inner]).all():     # a smaller neighbour tiled (M88)
                    out.setdefault(s, []).append(f'{suf}: the texels it takes from {t} (a join) differ')
    for s in stems:
        r = plan.rep.get(s)
        if r is None:
            continue
        if r != s:
            for suf in ('.png', '_n.png', '_orm.png', '_e.png', '.mat'):
                a, b = (os.path.join(pack, 'textures', x + suf) for x in (s, r))
                if os.path.exists(a) != os.path.exists(b) or (os.path.exists(a) and _bytes(a) != _bytes(b)):
                    out.setdefault(s, []).append(f'{suf} is not {r}\'s (a copy)')
        g = plan.group[r]
        if len(g) < 2 or g[0] in done:
            continue
        done.add(g[0])
        ims = {}
        for t in g:
            if os.path.exists(os.path.join(pack, 'textures', t + '.png')):
                ims[t] = [_load(os.path.join(pack, 'textures', t + suf)) if os.path.exists(os.path.join(pack, 'textures', t + suf)) else None
                          for suf in ('.png', '_n.png', '_orm.png')]
        for j, t in enumerate(g):
            for u in g[:j]:
                if t not in ims or u not in ims or orig[t].shape != orig[u].shape:
                    continue
                inner = groups.shared_interior(orig[t], orig[u], 4, groups.tiles(plan.res, g),
                                               holes=t not in getattr(plan, 'atlas', {}))
                if t in getattr(plan, 'atlas', {}):     # a skin's pieces at 4x: the texels around them are its own gutter
                    inner &= plan.atlas[t].mask(4)
                # only where t took u's texels: an earlier member equal there takes precedence, and
                # is equal to u there too
                for k, suf in enumerate(('.png', '_n.png', '_orm.png')):
                    a, b = ims[t][k], ims[u][k]
                    if a is None or b is None or not inner.any():
                        continue
                    if not (a[inner] == b[inner]).all():
                        out.setdefault(t, []).append(f'{suf}: texels shared with {u} differ ({float((a[inner] != b[inner]).any(axis=-1).mean()) * 100:.1f} %)')
    # a crop: its region of its source's files (9.5, M81)
    for s in stems:
        if s not in getattr(plan, 'crop', {}):
            continue
        big, y, x = plan.crop[s]
        h, w = orig[s].shape[:2]
        for suf in ('.png', '_n.png', '_orm.png'):
            a, b = (os.path.join(pack, 'textures', t + suf) for t in (s, big))
            if os.path.exists(a) and os.path.exists(b) and not np.array_equal(_load(a), _load(b)[4 * y:4 * (y + h), 4 * x:4 * (x + w)]):
                out.setdefault(s, []).append(f'{suf} is not its region of {big}\'s (a crop)')
    return out


REPORT = ('stem', 'tier', 'result', 'errors', 'notes')


def load_report(pack):
    """<pack>\\.texpack\\verify.csv: stem -> its last check (errors and notes joined with ' | ')."""
    import csv
    path = os.path.join(pack, '.texpack', 'verify.csv')
    if not os.path.exists(path):
        return {}
    with open(path, newline='', encoding='utf-8') as f:
        return {r['stem']: r for r in csv.DictReader(f)}


def _save_report(pack, rows):
    import csv
    if not os.path.isdir(os.path.join(pack, 'textures')):
        return          # not a pack (a mistyped --pack): nothing written there
    path = os.path.join(pack, '.texpack', 'verify.csv')
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', newline='', encoding='utf-8') as f:
        w = csv.DictWriter(f, REPORT, lineterminator='\n')
        w.writeheader()
        for s in sorted(rows):
            w.writerow({c: rows[s].get(c, '') for c in REPORT})


def run(ex, pack, sel, resolved, palette=None, classes=None, plan=None, orig=None):
    """Checks the selection and prints each texture's result; the results also go into
    <pack>\\.texpack\\verify.csv (a row per texture, the selection's replacing their earlier
    rows), which `reseed` and the review page read."""
    import redraw
    bad = 0
    n = 0
    report = load_report(pack)
    tab = materials.table(classes) if classes else {}
    made = {}
    if os.path.exists(os.path.join(pack, '.texpack', 'redraw.json')):
        with open(os.path.join(pack, '.texpack', 'redraw.json'), encoding='utf-8') as f:
            made = json.load(f)
    grp = groups_check(pack, plan, [e.stem for e in sel], orig, palette) if plan is not None else {}
    for e in sel:
        res = resolved[e.stem]
        if res.params['mode'] == 'skip' or res.tier == 'skip':
            continue
        n += 1
        atlas = getattr(plan, 'atlas', {}).get(e.stem) if plan is not None else None
        if redraw.redrawn(e.kind, res.tier) and (e.kind != 'skin' or atlas is not None):
            own, picture = None, None
            if plan is not None and e.stem in plan.rep:
                import groups
                r = plan.rep[e.stem]
                g = plan.group[r]
                j = g.index(r)
                joins = redraw.plan_joins(plan, g, orig, palette) if palette is not None and getattr(plan, 'join', None) else None
                own = groups.sources(g, orig, j, groups.tiles(plan.res, g), joins, holes=atlas is None) == j
                if r in getattr(plan, 'whole', {}):     # a piece: as the picture has it where pieces overlap (M86)
                    name, y, x = plan.whole[r]
                    img, _ = groups.compose([(p,) + tuple(plan.whole[p][1:]) for p in plan.pieces[name]], orig)
                    picture = img[y:y + orig[r].shape[0], x:x + orig[r].shape[1]]
            errs, notes = check_redraw(ex, pack, e, res, palette, tab, own,
                                       plan.repeats(e.stem) if plan is not None and e.stem in plan.rep else None, picture, atlas)
            back = (made.get(e.stem) or {}).get('put_back') or 0
            if back > SKIN_PUT_BACK:
                notes.append(f'{back} of the original\'s texels put back where the drawing was black')
        else:
            errs, notes = check(ex, pack, e, res)
        errs += grp.get(e.stem, [])
        if errs:
            bad += 1
        report[e.stem] = {'stem': e.stem, 'tier': res.tier, 'result': 'FAIL' if errs else 'ok',
                          'errors': ' | '.join(errs), 'notes': ' | '.join(notes)}
        print(f"{'FAIL' if errs else 'ok  '} {e.stem} ({res.tier + ', ' if res.tier else ''}{res.cls})"
              + ''.join(f"\n       {x}" for x in errs) + ''.join(f"\n       note: {x}" for x in notes))
    _save_report(pack, report)
    print(f"{n - bad} of {n} textures pass")
    return 1 if bad else 0
