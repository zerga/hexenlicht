"""texpack's redraw (story 9.1, E9's pilot; in `texpack.py run` since 9.4; docs/hexenlicht/PLAN.md
section 8): a texture's surface redrawn by an image-editing model, not only upscaled.

One pass through ComfyUI's core nodes with FLUX.2 klein 4B (DECISIONS M50): the 4x upscale of the
padded original is redrawn as a detailed material under a soft frontal light (`work\\<stem>_A.png`);
how far it may depart from the original is the texture's tier (9.3's labels); a family's layout
member gets its hero's drawing as a second image, a reference for the material (groups.py). Then,
in this process:
  broad    the drawing's soft falloff of light (bands on a tiled wall) out: its broad lightness
           replaced by the original's, on the whole padded drawing (light_guard);
  seams    the redrawn padding is blended into the tile's opposite edges;
  maps     normal and roughness from the redrawn image (PBRify, as 5.8), so the relief is
           where the drawn light shows it;
  light    the part of the image's brightness that the normal map's directions explain is
           divided out: the directional part (light from a side) fully, the frontal part
           (faces towards the viewer brighter, slopes and joints darker: a cavity term) by
           1 - `front`, so `front` of it stays (DECISIONS M47: a second edit "to an albedo"
           flattened the material away);
  bright   5.8's brightness match (M37, M43) per material (materials.py: 9.3's regions);
  colors   the original's broad colors put back (Oklab's a and b blurred at a tenth to a
           24th of the texture, by tier): the models draw real-world colors, Hexen II's
           palette is the theme;
  orm      roughness and metallic per material, roughness 1 in near-black cavities, the
           occlusion from the cavity term (materials.py; 9.7 uses it).
Liquids and lava keep their light as drawn (nothing to take out: the engine warps a liquid, lava
emits), but get the colors back too. Copies are drawn once, a set's members with one seed and
their shared texels made identical, their own rebalanced (groups.py). The stages write `work\\`, a last step
`textures\\` (MATERIALS.md's names); `.texpack\\redraw.json` keeps what each was made from and
9.1's numbers: seams, light left in, color drift, layout kept, brightness.

  python redraw.py sheet --packs klein=<pack>,other=<pack> --base <5.8 pack> --out <dir>
"""
import argparse
import hashlib
import io
import json
import os
import shutil
import sys
import time
import types

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402

import groups  # noqa: E402
import labels  # noqa: E402
import manifest  # noqa: E402
import materials  # noqa: E402
import pipeline  # noqa: E402
import skins  # noqa: E402
from imaging import _blur, _box, _corr, _enc, _from_oklab, _highpass, _lin, _oklab, _smooth  # noqa: E402,F401
from pipeline import LUM  # noqa: E402

GEN_PIXELS = 1024 * 1024        # the model's native size: the padded image is scaled to about this
REF_PIXELS = 512 * 512          # the hero's drawing as a reference: no slower than without (9.4's spike)
WHOLE_SCALE = 2.0               # a whole's model image at most this many times GEN_PIXELS (9.5, M87)
GEN = {'steps': 4, 'cfg': 1.0}  # klein, distilled

TIERS = ('reimagine', 'layout', 'faithful', 'painting', 'glass', 'liquid', 'lava', 'skin')     # what texpack.py run redraws
PROMPT_A = {
    'reimagine': (
        "Turn this low-resolution game texture into a high-resolution photorealistic material texture of {desc}. "
        "Keep the composition: the same number, size and arrangement of the parts, the same joint lines and the same colors. "
        "Redraw every surface with rich natural detail, grain, pores, chips, cracks, wear and grime, as a real {noun}. "
        "Soft even frontal light, no cast shadows. A flat orthographic view filling the whole image edge to edge, "
        "no perspective, no frame, no text."),
    'layout': (
        "Turn this low-resolution game texture into a high-resolution photorealistic texture of {desc}. "
        "Keep every shape, edge, ornament and part exactly where it is, with the same colors. "
        "Replace the blurry painted surface with real material detail: grain, pores, chips, scratches, wear and grime. "
        "Soft even frontal light, no cast shadows. A flat orthographic view filling the whole image edge to edge, "
        "no perspective, no frame, no text."),
    'faithful': (
        "Restore this low-resolution game texture as a sharp high-resolution image of {desc}. "
        "Keep every figure, symbol, letter, line and color exactly as it is; do not add, remove or change any content. "
        "Only make the edges crisp and add fine natural texture of the material. "
        "Soft even frontal light. A flat orthographic view filling the whole image edge to edge."),
}
PROMPT_A['glass'] = (
    "Turn this low-resolution game texture into a high-resolution texture of {desc}, seen flat against a uniform white "
    "backlight. Keep the window's shape, the tracery, the frame and every lead line exactly where they are. Replace whatever "
    "is painted behind the lead with translucent glass panes of even tints, slightly mottled, with no scene, landscape or "
    "objects visible through them. A flat orthographic view filling the whole image edge to edge, no text.")
# painting (9.5, the owner's Thysis review): a faithful picture the model must not model in 3D. The
# faithful prompt drew Egyptian murals as embossed reliefs with realistic anatomy whatever the
# description said; "flat areas of even colour inside crisp outlines" made them comic books; this
# keeps them painted (or cut as outlines) and old
PROMPT_A['painting'] = (
    "Restore this low-resolution game texture as a sharp high-resolution photograph of {desc}. "
    "It is ancient decoration on an old wall: the figures are painted on the surface or cut as shallow outlines, "
    "not modelled in 3D, with no raised relief. Show its age: chalky, faded and uneven mineral pigments, colour worn "
    "thin and patchy so the stone or plaster shows through, fine cracks, flaking, stains and grime. "
    "Keep every figure, symbol, line and color exactly where it is; do not add, remove or change any content. "
    "Soft even frontal light. A flat orthographic view filling the whole image edge to edge.")
PROMPT_A['liquid'] = PROMPT_A['faithful']
PROMPT_A['lava'] = PROMPT_A['faithful']
# skin (9.6): a model's atlas, each piece kept as it is. 9.6's spike: the angel statue's pieces
# stayed grey stone without invented figures under it ("repaint every piece ... keep every piece
# where it is" drew some red stone and, given a filled background, kneeling figures in them);
# the pieces placed in words drew what they named where the words put it (horns onto the
# archer's pauldrons), so the description names materials and colors, not where pieces lie
PROMPT_A['skin'] = (
    "This is the texture atlas of a 3D game model, its pieces laid out flat on a black background: {desc}. "
    "Restore every piece at high resolution as real materials: scratches, dents and wear in metal, grain in leather and wood, "
    "weave in cloth, pores, wrinkles and scales in skin and hide. Each piece keeps exactly its own content, outlines and colors: "
    "do not add, remove or move anything, and do not draw faces, eyes, horns, figures or ornaments where the piece has none. "
    "Soft even frontal light, no cast shadows, no text.")
# `detail=hard`: the soft materials' words painted leather grain onto the mana's crystal
PROMPT_SKIN_HARD = (
    "This is the texture atlas of a 3D game model, its pieces laid out flat on a black background: {desc}. "
    "Restore every piece at high resolution as the real, hard, smooth material, with clean flat surfaces, crisp edges, "
    "fine natural variation inside the material and a few small chips. Each piece keeps exactly its own content, outlines and colors: "
    "do not add, remove or move anything. Soft even frontal light, no cast shadows, no text.")
# `detail=flat`: an atlas the model takes for a picture of the object. "Its pieces laid out flat on a
# black background" and a description of the thing (a chair, a catapult, a shard of ice) drew that
# thing on black across the sheet, the pieces under the black lost (the owner's playtest, 2026-12-24);
# this names patches of material only, filled to their edges, and so must the row's description
PROMPT_SKIN_FLAT = (
    "This is a flat sheet of surface material samples: {desc}. "
    "Redraw the whole sheet at high resolution as the same flat samples of real material, seen straight from the front. "
    "Every patch stays exactly where it is, with its own outline, brightness and colors, and is filled with its material right up to its edges. "
    "It is not a picture of an object: draw no object, no scene, no depth, no gaps and no black areas that are not there now. "
    "Soft even frontal light, no cast shadows, no text.")
SKIN_PROMPTS = {'hard': PROMPT_SKIN_HARD, 'flat': PROMPT_SKIN_FLAT}
# the hero as image 2 (9.4's spike: the material followed it, the layout stayed image 1's)
PROMPT_REF = (" Image 2 is only a reference for the material: draw the surfaces of image 1 as the same {noun}, "
              "with the same kind of detail, grain, wear and finish as image 2, but keep image 1's own layout, shapes and colors.")
AS_DRAWN = ('liquid', 'lava')       # no light taken out (a liquid is warped, lava emits); colors put back as for all
FINISH_TIERS = ('reimagine', 'layout')  # the tiers a family's finish reaches (9.5)
FRONT = 0.5                         # how much of the frontal (cavity) shading stays
# the color guard: how much of the original's broad colors comes back, and at what scale (a
# fraction of the texture's short side): coarse where the shapes may move, fine where they stay
COLOR_GUARD = {'reimagine': (0.8, 1 / 10), 'layout': (1.0, 1 / 24), 'faithful': (1.0, 1 / 24), 'painting': (1.0, 1 / 24),
               'glass': (1.0, 1 / 2), 'liquid': (1.0, 1 / 24), 'lava': (1.0, 1 / 24)}
# glass: only the window's overall tint comes back, and not the original's broad lightness
# (light_guard): Raven painted a scene behind the lead, and at a 24th the guards put it back
# as grey bands across the new panes (9.5's review of rtex018)
NO_LIGHT_GUARD = ('glass',)
SPECIAL = range(240, 255)           # the palette's saturated row (the archer's green eyes are 243-246): kept as Raven drew it
LIGHT_GUARD = 1 / 4                 # light_guard's scale: the original's broad lightness, coarser than the parts
# skins (9.6; DECISIONS M90-): the skin as it is around its pieces (the black too: with it filled the
# model drew figures into the angel statue's pieces), a padding of 8 texels (it doesn't tile: a
# quarter of its side only takes pixels from the pieces), the model's image about the pack's own size
# but 1 to 2 megapixels (9.6's spike: layout kept 0.72 at 1 MP, 0.78 at 2; the archer's mask kept),
# the light guard at a 32nd (Raven's painted form shading: the models are low-poly) inside the pieces
SKIN_PAD = 8
SKIN_SCALE = 2.0
SKIN_GUARD = 1 / 32
SKIN_REBALANCE = (0.8, 1.25)  # a skin set's own texels' brightness factor at most (_rebalance)
SEAM_PASSES = 3                     # a skin's seam blends (_draw_skin): where seams meet one pass leaves a step
GLOW = 0.1                          # a skin's glowing texels' emission (`glow=`; 0: none): the archer's eye in the game


# -- the workflow ----------------------------------------------------------------

def workflow(models, image_name, prompt, seed, w, h, upscaler=None, ref_name=None, ref_size=None):
    """The edit as ComfyUI's template for klein (image_flux2_klein_image_edit_4b_distilled), the
    image scaled to w x h by us rather than to a megapixel; a reference image (ref_name, scaled to
    ref_size) is a second ReferenceLatent on both conditionings. models: classes.toml's [redraw]."""
    wf = {'4': {'class_type': 'LoadImage', 'inputs': {'image': image_name}}}
    src = ['4', 0]
    if upscaler:
        wf['5'] = {'class_type': 'UpscaleModelLoader', 'inputs': {'model_name': upscaler}}
        wf['6'] = {'class_type': 'ImageUpscaleWithModel', 'inputs': {'upscale_model': ['5', 0], 'image': src}}
        src = ['6', 0]
    wf.update({
        '1': {'class_type': 'UNETLoader', 'inputs': {'unet_name': models['generator'], 'weight_dtype': 'default'}},
        '2': {'class_type': 'CLIPLoader', 'inputs': {'clip_name': models['text_encoder'], 'type': 'flux2', 'device': 'default'}},
        '3': {'class_type': 'VAELoader', 'inputs': {'vae_name': models['vae']}},
        '9': {'class_type': 'ImageScale', 'inputs': {'image': src, 'upscale_method': 'lanczos', 'width': w, 'height': h, 'crop': 'disabled'}},
        '10': {'class_type': 'VAEEncode', 'inputs': {'pixels': ['9', 0], 'vae': ['3', 0]}},
        '11': {'class_type': 'CLIPTextEncode', 'inputs': {'text': prompt, 'clip': ['2', 0]}},
        '12': {'class_type': 'ConditioningZeroOut', 'inputs': {'conditioning': ['11', 0]}},    # the distilled model ignores a negative
        '13': {'class_type': 'ReferenceLatent', 'inputs': {'conditioning': ['11', 0], 'latent': ['10', 0]}},
        '14': {'class_type': 'ReferenceLatent', 'inputs': {'conditioning': ['12', 0], 'latent': ['10', 0]}},
        '15': {'class_type': 'EmptyFlux2LatentImage', 'inputs': {'width': w, 'height': h, 'batch_size': 1}},
        '16': {'class_type': 'Flux2Scheduler', 'inputs': {'steps': GEN['steps'], 'width': w, 'height': h}},
        '17': {'class_type': 'KSamplerSelect', 'inputs': {'sampler_name': 'euler'}},
        '18': {'class_type': 'CFGGuider', 'inputs': {'model': ['1', 0], 'positive': ['13', 0], 'negative': ['14', 0], 'cfg': GEN['cfg']}},
        '19': {'class_type': 'RandomNoise', 'inputs': {'noise_seed': seed}},
        '20': {'class_type': 'SamplerCustomAdvanced', 'inputs': {'noise': ['19', 0], 'guider': ['18', 0], 'sampler': ['17', 0],
                                                                 'sigmas': ['16', 0], 'latent_image': ['15', 0]}},
        '21': {'class_type': 'VAEDecode', 'inputs': {'samples': ['20', 0], 'vae': ['3', 0]}},
        '22': {'class_type': 'PreviewImage', 'inputs': {'images': ['21', 0]}},
    })
    if ref_name:
        rw, rh = ref_size
        wf['40'] = {'class_type': 'LoadImage', 'inputs': {'image': ref_name}}
        wf['41'] = {'class_type': 'ImageScale', 'inputs': {'image': ['40', 0], 'upscale_method': 'lanczos', 'width': rw, 'height': rh, 'crop': 'disabled'}}
        wf['42'] = {'class_type': 'VAEEncode', 'inputs': {'pixels': ['41', 0], 'vae': ['3', 0]}}
        wf['43'] = {'class_type': 'ReferenceLatent', 'inputs': {'conditioning': ['13', 0], 'latent': ['42', 0]}}
        wf['44'] = {'class_type': 'ReferenceLatent', 'inputs': {'conditioning': ['14', 0], 'latent': ['42', 0]}}
        wf['18']['inputs']['positive'] = ['43', 0]
        wf['18']['inputs']['negative'] = ['44', 0]
    return wf


def gen_size(pw, ph, mult=16, pixels=GEN_PIXELS):
    s = (pixels / (pw * ph)) ** 0.5
    return max(mult, int(round(pw * s / mult)) * mult), max(mult, int(round(ph * s / mult)) * mult)


# -- the stages ----------------------------------------------------------------

def join_texels(stem, orig, ramps, palette):
    """A join's texels of a texture (groups.unify's joins; 9.5, M85): None where they go by equal
    originals (`join=<stem>`), else the texels of its original in those ramps, closed and the
    specks dropped (`join=<stem>@<ramp>,...`; groups.join_mask)."""
    if not ramps:
        return None
    import labels
    bad = [r for r in ramps if r not in labels.RAMP_NAMES]
    if bad:
        raise ValueError(f"{stem}: join=...@{','.join(ramps)}: {', '.join(bad)} not a ramp ({', '.join(labels.RAMP_NAMES)})")
    rr = labels.texel_ramps(orig, palette)
    return groups.join_mask(np.isin(rr, [labels.RAMP_NAMES.index(r) for r in ramps]))


def plan_joins(plan, g, orig, palette):
    """The joins of a set's members, as groups.unify and groups.sources take them."""
    return {t: (j, join_texels(t, orig[t], r, palette)) for t in g if t in plan.join for j, r in [plan.join[t]]}


def mirror_x(big, m4, w4):
    """`mirror=x` (9.5): a symmetrical ornament drawn symmetrical (the model doesn't keep Raven's
    symmetry: rtex258's capital 0.92 left against right, its six drawings 0.57-0.81). The model's
    image at 4x: its left half, mirrored about the tile's middle, over its right half (the padding
    is even on both sides but for pad's one extra column, which stays as drawn), before every
    stage, so the maps follow."""
    out = big.copy()
    c = m4 + w4 // 2
    n = min(c, big.shape[1] - c)
    out[:, c:c + n] = big[:, c - n:c][:, ::-1]
    return out


def blend_seams(big, m4, h4, w4, x=True):
    """big: the model's image at 4x the padded size; m4 the padding at 4x, (h4, w4) the tile.
    The padding right of the tile is the model's drawing of what follows the right edge, the
    tile's left edge wrapped round: the tile's left band is faded from it into the tile's own
    (and the top band from the bottom padding), so the right edge meets the left without a step.
    x=False: only the top band (`tile=y`, a strip that doesn't repeat across)."""
    k = max(2, m4 // 2)
    e = big[m4:m4 + h4 + k, m4:m4 + w4 + k].astype(np.float64)     # the tile, a band of the padding right and below
    ax = (0.5 - 0.5 * np.cos(np.linspace(0, np.pi, k)))[None, :, None]     # 0 at the edge, 1 inside
    if x:
        e[:, :k] = e[:, w4:w4 + k] * (1 - ax) + e[:, :k] * ax              # the band below too: the corners meet
    ay = ax.transpose(1, 0, 2)
    e[:k] = e[h4:h4 + k] * (1 - ay) + e[:k] * ay
    return np.clip(np.round(e[:h4, :w4]), 0, 255).astype(np.uint8)


def shading_fit(rgb, normal, r, mask=None, wrap=False):
    """The brightness detail the normal map explains: high-passed log luminance regressed on
    the high-passed normal's x, y (a light from a side) and z (from the front). Returns the
    coefficients and the multiple correlations of the directional fit (x, y) and of all three."""
    ly = np.log(np.maximum(_lin(rgb) @ LUM, 1e-4))
    n = normal.astype(np.float64) / 127.5 - 1.0
    t = _highpass(ly, r, wrap)
    X = np.stack([_highpass(n[..., k], r, wrap) for k in range(3)], -1)
    sel = mask if mask is not None else np.ones(t.shape, bool)
    tv, Xv = t[sel], X[sel]
    tot = (tv * tv).sum()
    if tot <= 0:
        return np.zeros(3), 0.0, 0.0
    c, *_ = np.linalg.lstsq(Xv, tv, rcond=None)
    cd, *_ = np.linalg.lstsq(Xv[:, :2], tv, rcond=None)
    r_all = 1 - ((tv - Xv @ c) ** 2).sum() / tot
    r_dir = 1 - ((tv - Xv[:, :2] @ cd) ** 2).sum() / tot
    return c, float(np.sqrt(max(r_dir, 0))), float(np.sqrt(max(r_all, 0)))


def take_light_out(rgb, normal, r, front=FRONT, mask=None, wrap=False):
    """Divides out the shading shading_fit finds: the directional part fully, the frontal by
    1 - front. The mean brightness is kept (the brightness match comes after)."""
    c, _, _ = shading_fit(rgb, normal, r, mask, wrap)
    n = normal.astype(np.float64) / 127.5 - 1.0
    shade = c[0] * n[..., 0] + c[1] * n[..., 1] + (1.0 - front) * c[2] * n[..., 2]
    shade = shade - _blur(shade, r, wrap)       # the detail only, as fitted: the broad brightness stays
    lin = _lin(rgb)
    out = lin * np.exp(-shade)[..., None]
    y0, y1 = (lin @ LUM).mean(), (out @ LUM).mean()
    return _enc(out * (y0 / y1 if y1 > 0 else 1.0)), c


def _guard_blur(inside):
    """The guards' blur: everywhere, or within `inside` only (a skin's pieces: the black around a
    piece neither darkens nor greys its edge, skins.masked_smooth)."""
    if inside is None:
        return _smooth
    return lambda y, r, wrap=False: skins.masked_smooth(y, inside, r, lambda a, rr: _smooth(a, rr, wrap))


def color_guard(orig, rgb, strength, frac, wrap=False, mask=None, inside=None):
    """Puts the original's broad colors back: in Oklab, the result's a and b blurred at frac of
    the texture's short side are replaced by the original's (upscaled smoothly), times strength;
    lightness is left to the brightness match. Keeps the stone-by-stone hue of Raven's palette.
    inside: blurred within these texels only, and only they changed (a skin's pieces, 9.6)."""
    if strength <= 0:
        return rgb
    h, w = rgb.shape[:2]
    o = np.asarray(Image.fromarray(orig).resize((w, h), Image.BICUBIC))
    r = max(2, int(min(h, w) * frac))
    lab_o, lab = _oklab(_lin(o)), _oklab(_lin(rgb))
    out = lab.copy()
    blur = _guard_blur(inside)
    mask = inside if inside is not None else mask
    for k in (1, 2):
        out[..., k] = lab[..., k] + strength * (blur(lab_o[..., k], r, wrap) - blur(lab[..., k], r, wrap))
    res = _enc(_from_oklab(out))
    if mask is not None:
        res = np.where(mask[..., None], res, rgb)
    return res


def light_guard(orig, rgb, frac=None, mask=None, inside=None):
    """Takes out the light take_light_out can't see: a soft gradient across the whole drawing (the
    model's frontal light falling off; 9.4's oak planks came out a third darker at one end), which
    the normal map doesn't explain, so a tiled wall bands. The result's log luminance blurred at
    frac of the texture's short side is replaced by the original's (upscaled smoothly), its mean
    kept: Raven's broad light and dark pattern, at a scale coarser than the parts. Hue kept; the
    brightness match follows. The blur mirrors the edges even where the texture tiles: the
    falloff doesn't wrap round, and a wrapped blur averages the dark end with the light one right
    where the band is (a synthetic falloff kept 0.75 of its step that way). inside: blurred within
    these texels only, and only they changed (a skin's pieces, 9.6)."""
    frac = LIGHT_GUARD if frac is None else frac
    h, w = rgb.shape[:2]
    o = np.asarray(Image.fromarray(orig).resize((w, h), Image.BICUBIC))
    r = max(2, int(min(h, w) * frac))
    lin = _lin(rgb)
    lo = np.log(np.maximum(_lin(o) @ LUM, 1e-4))
    ly = np.log(np.maximum(lin @ LUM, 1e-4))
    blur = _guard_blur(inside)
    mask = inside if inside is not None else mask
    d = blur(lo, r, False) - blur(ly, r, False)
    d -= d[mask].mean() if mask is not None and mask.any() else d.mean()
    res = _enc(lin * np.exp(d)[..., None])
    if mask is not None:
        res = np.where(mask[..., None], res, rgb)
    return res


def load_palette(data_dir):
    """The game's palette (gfx/palette.lmp in data1's pak0.pak), 256 x 3, or None."""
    import struct
    path = os.path.join(data_dir, 'data1', 'pak0.pak')
    if not os.path.exists(path):
        return None
    with open(path, 'rb') as f:
        head = f.read(12)
        _, dofs, dlen = struct.unpack('<4sii', head)
        f.seek(dofs)
        d = f.read(dlen)
        for e in range(dlen // 64):
            name, pos, ln = struct.unpack_from('<56sii', d, e * 64)
            if name.split(b'\0')[0] == b'gfx/palette.lmp':
                f.seek(pos)
                return np.frombuffer(f.read(768), np.uint8).reshape(256, 3).copy()
    return None


def special_mask(rgb, palette):
    """The texels drawn in the palette's saturated row (SPECIAL): glowing eyes, gems, the archer's arrow."""
    if palette is None:
        return None
    key = rgb[..., 0].astype(np.int32) << 16 | rgb[..., 1].astype(np.int32) << 8 | rgb[..., 2]
    pk = palette[:, 0].astype(np.int32) << 16 | palette[:, 1].astype(np.int32) << 8 | palette[:, 2]
    m = np.isin(key, pk[list(SPECIAL)])
    return m if m.any() else None


def eye_texels(rgb, inside, palette, eyes, stem=''):
    """A row's `eyes=` (9.6): the texels drawn in the named palette colours inside the named boxes of
    the atlas (((x0, y0, x1, y1), colours), ...; both corners included) and the model's pieces (inside). A box that finds none is a mistake."""
    out = np.zeros(rgb.shape[:2], bool)
    for (x0, y0, x1, y1), cols in eyes:
        box = np.zeros_like(out)
        box[y0:y1 + 1, x0:x1 + 1] = True
        m = box & inside & (rgb[..., None, :] == palette[list(cols)]).all(-1).any(-1)
        if not m.any():
            raise ValueError(f"{stem}: eyes=: no texel of its pieces in the colours {', '.join(map(str, cols))} in {x0},{y0},{x1},{y1}")
        out |= m
    return out


def skin_special(rgb, inside, pieces, palette, eyes=None, stem=''):
    """A skin's glowing texels (as Raven drew it, not mirrored) and their share of its pieces;
    (None, share) where there are none or it is mostly them (a fireball: nothing of it is an eye).
    eyes: a row's `eyes=`, texels that count as glowing in the palette's other colours."""
    m = special_mask(rgb, palette)
    if eyes and palette is not None:
        e = eye_texels(rgb, inside, palette, eyes, stem)
        m = e if m is None else m | e
    if m is None or not (m & inside).any():
        return None, 0.0
    share = float((m & inside)[pieces].mean())
    return (m & inside if share <= SKIN_SPECIAL_MAX else None), share


def keep_special(alb, orig, special, wrap=False):
    """The special texels' original colors over the result (upscaled smoothly, a soft edge)."""
    h4, w4 = alb.shape[:2]
    o = np.asarray(Image.fromarray(orig).resize((w4, h4), Image.LANCZOS)).astype(np.float64)
    m = np.asarray(Image.fromarray(special.astype(np.uint8) * 255).resize((w4, h4), Image.BILINEAR)).astype(np.float64) / 255
    m = np.clip(_smooth(m, max(1, w4 // max(1, orig.shape[1]) // 2), wrap) * 1.5, 0, 1)[..., None]
    return np.clip(np.round(alb * (1 - m) + o * m), 0, 255).astype(np.uint8)


# -- the numbers ---------------------------------------------------------------

def seam_score(rgb, axes='xy'):
    """The step across the wrap (last column to first, last row to first) against the mean
    step between neighbours inside: about 1 when the texture tiles without a seam. axes='y':
    the rows' wrap only (`tile=y`)."""
    a = _lin(rgb) @ LUM
    if axes == 'y':
        inner = np.abs(np.diff(a, axis=0)).mean()
        return float(np.abs(a[0, :] - a[-1, :]).mean() / inner) if inner > 0 else 0.0
    inner = (np.abs(np.diff(a, axis=1)).mean() + np.abs(np.diff(a, axis=0)).mean()) / 2
    edge = (np.abs(a[:, 0] - a[:, -1]).mean() + np.abs(a[0, :] - a[-1, :]).mean()) / 2
    return float(edge / inner) if inner > 0 else 0.0


def broad_step(rgb):
    """A band when tiled that seam_score's texel steps don't see: the mean luminance of the first
    eighth of the rows (columns) against the last eighth's, the larger, against the mean (9.4)."""
    y = _lin(rgb) @ LUM
    kh, kw = max(1, y.shape[0] // 8), max(1, y.shape[1] // 8)
    mu = float(y.mean())
    return max(abs(y[:kh].mean() - y[-kh:].mean()), abs(y[:, :kw].mean() - y[:, -kw:].mean())) / mu if mu > 0 else 0.0


def color_drift(orig, out):
    """The broad colors' change: both averaged in blocks of an eighth of the original's short
    side, in Oklab, the mean distance of their a, b (hue and chroma; the brightness is matched apart)."""
    f0 = max(1, min(orig.shape[:2]) // 8)
    k = out.shape[0] // orig.shape[0]
    a = _oklab(_box(_lin(orig), f0))
    b = _oklab(_box(_lin(out), f0 * k))
    h, w = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    return float(np.sqrt(((a[:h, :w, 1:] - b[:h, :w, 1:]) ** 2).sum(axis=2)).mean())


def layout_kept(orig, out, ratio=None, mask=None):
    """The original's shapes in the result: the correlation of their luminance detail, the
    result scaled down to the original's size. ratio: per texel of the original its material's
    albedo ratio (materials.ratio_map: metals 5 times brighter than the stone around them would
    read as moved shapes). mask: the original's texels that count (a skin's pieces, 9.6)."""
    k = out.shape[0] // orig.shape[0]
    a = _lin(orig[..., :3]) @ LUM
    if ratio is not None:
        a = a * ratio[:a.shape[0], :a.shape[1]]
    b = _box(_lin(out[..., :3]) @ LUM, k)
    h, w = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    r = max(2, min(h, w) // 8)
    return _corr(_highpass(a[:h, :w], r), _highpass(b[:h, :w], r), None if mask is None else mask[:h, :w])


def dark_fraction(rgb, q=0.2, mask=None):
    """The mean linear luminance of the darkest 20 % (M43's measure, on the texture)."""
    y = _lin(rgb) @ LUM
    y = np.sort((y[mask] if mask is not None else y).ravel())
    return float(y[: max(1, int(len(y) * q))].mean())




# -- the driver ----------------------------------------------------------------

REDRAW_VERSION = '9.5.2'    # bump when a stage's output changes: a run then redoes what an older one made
FINISH_VERSION = '9.5.4'    # bump when the last step's changes (unify): a run then rewrites textures only
MIRROR_VERSION = 2          # skins.Atlas.mirror's: a change draws the skins with `mirror=` again
SKIN_VERSION = '9.6.12'     # bump when a skin's own stages change (_draw_skin): the world's stay as they are

SPECIAL_MAX = 0.05          # a texture mostly in the special row (rtex465, the water) is redrawn, not kept
SKIN_SPECIAL_MAX = 0.3      # a skin's limit: the mana's runes are 5-8 % of it, the Purifier's glow 23 %
MAPS = ('.png', '_n.png', '_orm.png')
STALE = ('_n.png', '_orm.png', '_r.png', '_m.png', '_e.png', '.mat')    # what an earlier run or class may have left


def anim_base(stem):
    """An animated texture's frames (+0rune1 ... +4rune1, +arune1) share one seed, a variant's
    qualifier (~crc, other pixels per frame) left out too: with different noise their stone
    would flicker from frame to frame."""
    stem = stem.split('~')[0]
    return stem[2:] if len(stem) > 2 and stem[0] == '+' and stem[1].isalnum() else stem


def _key(data, fields):
    return hashlib.sha1(data + json.dumps(fields, sort_keys=True).encode()).hexdigest()


def _rgba(path):
    rgb, a = pipeline.read_png(path)
    return np.dstack([rgb, a]) if a is not None else rgb


def redrawn(kind, tier):
    """Whether a texture is redrawn: a world or liquid texture of a redrawn tier, a skin of the
    `skin` tier (9.6); the rest take 5.8's upscale."""
    return (kind in ('world', 'liquid') and tier in TIERS and tier != 'skin') or (kind == 'skin' and tier == 'skin')


def export_plan(ex, entries, rows, classes, census, leads, models=None):
    """Every redrawn texture of the export (world and liquid textures of TIERS; with models, a
    skins.Models, the skins of the `skin` tier too): their resolved rows, their originals' pixels
    and the plan of their copies, sets and heroes (groups.py). A skin's texels outside its pieces
    are holes in its pixels (no shared texels, no copy by them), its Atlas in plan.atlas."""
    res, atlas = {}, {}
    for s, e in entries.items():
        if e.kind in ('world', 'liquid'):
            r = manifest.resolve(s, e.kind, rows, classes)
            if r.tier in TIERS and r.tier != 'skin':
                res[s] = r
        elif e.kind == 'skin' and models is not None:
            r = manifest.resolve(s, e.kind, rows, classes)
            if r.tier == 'skin':
                at = models.atlas(e)
                if at is None:
                    raise ValueError(f"{s}: its model is not in the game data's paks (--data)")
                res[s], atlas[s] = r, at
    pix = {s: _rgba(os.path.join(ex, entries[s].file)) for s in res}
    for s, at in atlas.items():
        p = pix[s]
        a = p[..., 3] if p.shape[-1] == 4 else np.full(p.shape[:2], 255, np.uint8)
        pix[s] = np.dstack([p[..., :3], np.where(at.mask(1), a, 0).astype(np.uint8)])
    plan = groups.Plan(sorted(res), res, pix, census, leads, model={s: at.geometry() for s, at in atlas.items()})
    plan.atlas = atlas
    return res, pix, plan


class Redraw:
    """Redraws a selection into a pack: plans the copies, sets and heroes over every redrawn
    texture of the export (groups.py), draws in that order into work\\, then writes textures\\."""

    def __init__(self, export_dir, out_dir, classes, comfy, entries, rows, census, leads, palette,
                 seed=9100, front=FRONT, restart_every=80, log=print, finishes=None, models=None):
        self.ex, self.classes, self.comfy = export_dir, classes, comfy
        self.entries, self.palette, self.seed, self.front, self.log = entries, palette, seed, front, log
        self.restart_every, self.edits, self.started, self.maps = restart_every, 0, False, None
        self.seeds = {}                 # stem -> seed, over the rows' (9.5's hero candidates)
        self.census = census or {}
        self.finishes = dict(finishes or {})    # family -> its finish (families.csv; 9.5)
        self.mtab = materials.table(classes)
        if not census:
            # the census orders a set (the most area first: its seed) and picks a copy's source
            log("redraw: no census.csv: sets and copies ordered by name, their seeds differ from a run with it")
        self.res, self.orig, self.plan = export_plan(export_dir, entries, rows, classes, census, leads, models)
        self.atlas = self.plan.atlas        # a skin's model (9.6)
        self.entries = dict(entries)        # and the wholes' (groups.py), not the caller's
        self.wholes = {}
        for name, pieces in sorted(self.plan.pieces.items()):
            self._add_whole(name, pieces, rows, classes)
        self.open(out_dir)

    def _add_whole(self, name, pieces, rows, classes):
        """A picture its pieces' rows name (`whole=<name>@<y>,<x>`): their originals put together
        (where they overlap, the piece further down, then right: M86; its row's `mirror=xy` adds
        them mirrored to the right and below: M87), labeled by the row of its own name, drawn like
        a texture (it has no file of its own)."""
        at = [(s,) + tuple(self.plan.whole[s][1:]) for s in pieces]
        img, cover = groups.compose(at, self.orig)
        if (cover == 0).any():
            raise ValueError(f"{name}: its pieces {', '.join(pieces)} leave a gap in it")
        r = manifest.resolve(name, 'world', rows, classes)
        if r.tier not in TIERS:
            raise ValueError(f"{name}: the pieces' picture needs a labeled row of its own with a redrawn tier")
        if r.params.get('mirror') == 'xy':
            img = groups.mirror_xy(img)
        H, W = img.shape[:2]
        self.res[name], self.orig[name], self.wholes[name] = r, img, at
        self.entries[name] = types.SimpleNamespace(stem=name, file=None, name=name, w=W, h=H, kind='world',
                                                   alpha=self.entries[pieces[0]].alpha, used_in=[], paks=[])

    def _gen_scale(self, stem):
        """The model image's size against a texture's: a whole is drawn as finely as its largest
        piece would be alone (the sundial at 2 MP; at 1 MP it came out softer), at most twice
        (WHOLE_SCALE: at 4 MP the model drew tibet5's hexagonal slab a third larger than Raven's
        in all six seeds, at 2 MP on its outline). A skin: about the pack's own size, 1 to SKIN_SCALE
        times (9.6)."""
        if stem in self.atlas:
            _, ph, pw = self._geometry(stem)
            return float(np.clip(16 * pw * ph / GEN_PIXELS, 1.0, SKIN_SCALE))
        if stem not in self.wholes:
            return 1.0
        e = self.entries[stem]
        return float(min(WHOLE_SCALE, e.w * e.h / max(self.entries[s].w * self.entries[s].h for s, _, _ in self.wholes[stem])))

    def _part_of(self, stem):
        """(the drawing it is cut from, y, x) for a crop or a whole's piece, else None."""
        return self.plan.whole.get(stem) or self.plan.crop.get(stem)

    def root_of(self, stem):
        """The texture or whole a part's drawing comes from (the stem itself if it is no part)."""
        part = self._part_of(stem)
        return self.root_of(part[0]) if part else stem

    def _a_file(self, stem):
        """The model image a texture's drawing comes from (a part's: its source's)."""
        return self._path('work', self.root_of(stem), '_A.png')

    def open(self, out_dir):
        """Draw into this pack from now on (its own work\\, textures\\ and state)."""
        self.out = out_dir
        self.memo = {}          # what draw() returned in this pack since: a whole and a crop's source drawn once
        self.state_path = os.path.join(out_dir, '.texpack', 'redraw.json')
        self.state = {}         # its folder made when there is something to save (a review of a mistyped --pack makes none)
        if os.path.exists(self.state_path):
            with open(self.state_path) as f:
                self.state = json.load(f)

    def _save(self):
        os.makedirs(os.path.dirname(self.state_path), exist_ok=True)
        tmp = self.state_path + '.tmp'      # written whole, then put in place: a stopped run leaves the last state
        with open(tmp, 'w') as f:
            json.dump(self.state, f, indent=1, sort_keys=True)
        os.replace(tmp, self.state_path)

    def _path(self, where, stem, suffix):
        return os.path.join(self.out, where, stem + suffix)

    def _write(self, where, stem, suffix, data):
        path = self._path(where, stem, suffix)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'wb' if isinstance(data, bytes) else 'w', **({} if isinstance(data, bytes) else {'newline': '\n'})) as f:
            f.write(data)

    @staticmethod
    def _copy(src, dst):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)

    def _edit(self, rgb, prompt, seed, w, h, ref=None):
        if not self.started:            # only when a texture needs the model (--reuse may never)
            self.comfy.start()
            self.started = True
        elif self.restart_every and self.edits and self.edits % self.restart_every == 0:
            # ComfyUI's caches grow over a long run until a texture takes four times as long (5.8)
            self.comfy.stop()
            self.comfy.start(log=lambda m: None)
        name = self.comfy.upload('redraw_in.png', pipeline.png_bytes(rgb))
        ref_name = ref_size = None
        if ref is not None:
            ref_name = self.comfy.upload('redraw_ref.png', pipeline.png_bytes(ref))
            ref_size = gen_size(ref.shape[1], ref.shape[0], pixels=REF_PIXELS)
        t0 = time.time()
        out = self.comfy.run(workflow(self.classes['redraw'], name, prompt, seed, w, h,
                                      self.classes['models']['upscaler'], ref_name, ref_size))
        self.edits += 1
        return np.asarray(Image.open(io.BytesIO(out)).convert('RGB')).copy(), time.time() - t0

    def _geometry(self, stem):
        e = self.entries[stem]
        m = SKIN_PAD if stem in self.atlas else pipeline.margin_for(e.w, e.h)
        ph, pw = e.h + 2 * m + (e.h + 2 * m) % 2, e.w + 2 * m + (e.w + 2 * m) % 2      # pipeline.pad(..., even=True)'s
        return m, ph, pw

    def _hero_tile(self, hero):
        """The hero's drawing, its tile without the padding: the reference image (a part's: cut
        from its source's)."""
        part = self._part_of(hero)
        if part:
            src, y, x = part
            t, es, e = self._hero_tile(src), self.entries[src], self.entries[hero]
            ky, kx = t.shape[0] / es.h, t.shape[1] / es.w
            return t[round(y * ky):round((y + e.h) * ky), round(x * kx):round((x + e.w) * kx)].copy()
        a = np.asarray(Image.open(self._path('work', hero, '_A.png')).convert('RGB'))
        e = self.entries[hero]
        m, ph, pw = self._geometry(hero)
        H, W = a.shape[:2]
        return a[round(m * H / ph):round((m + e.h) * H / ph), round(m * W / pw):round((m + e.w) * W / pw)].copy()

    def description(self, stem):
        """The prompt's description: the label's, and for a reimagine or layout member its
        family's finish (9.5: the owner's pick of how worn the family is; faithful members keep
        theirs, their content must not change)."""
        res = self.res[stem]
        desc = res.description or res.params['noun']
        fin = self.finishes.get(res.family) if res.tier in FINISH_TIERS else None
        return f"{desc.rstrip('. ')}; {fin}" if fin else desc

    def seed_of(self, stem):
        """A set's seed: one given for a member (`seeds`: a hero candidate's), else the first
        `seed=` override among its members (in the set's order), else from its first member's
        name. A whole: one given for it or a piece, else its row's, else from its name."""
        if stem in self.wholes:
            for s in [stem] + [p for p, _, _ in self.wholes[stem]]:
                if s in self.seeds:
                    return self.seeds[s]
            return int(self.res[stem].params['seed']) if 'seed' in self.res[stem].params else pipeline.seed_for(stem, self.seed)
        g = self.plan.group[stem]
        for s in g:
            if s in self.seeds:
                return self.seeds[s]
        for s in g:
            if 'seed' in self.res[s].params:
                return int(self.res[s].params['seed'])
        return pipeline.seed_for(anim_base(g[0]), self.seed)

    def draw(self, stem, force=False, reuse=False):
        """Draws one texture into work\\ unless it was made from the same model image and stages:
        two keys, the model image's (the source, the prompt, the seed, the size, the hero's
        drawing) and the stages' (the class's and the materials' values, the models, --front, this
        tool's version). reuse: the model's image from an earlier run (work\\<stem>_A.png, its
        key and time kept), the stages after it redone. A crop or a whole's piece is cut from its
        source's drawing (_cut); each is drawn once in a pack (memo: a whole for all its pieces)."""
        if stem not in self.memo:
            self.memo[stem] = (self._cut(stem, force, reuse) if self._part_of(stem) else
                               self._draw_skin(stem, force, reuse) if stem in self.atlas else self._draw(stem, force, reuse))
        return self.memo[stem]

    def _draw(self, stem, force=False, reuse=False):
        e, res = self.entries[stem], self.res[stem]
        p, tier = res.params, res.tier
        if p.get('mirror') == 'xy' and stem not in self.wholes:
            raise ValueError(f"{stem}: mirror=xy is a whole's (its pieces mirrored right and down): this row is no picture's")
        if e.file is None:              # a whole: its pieces' originals put together
            png = pipeline.png_bytes(self.orig[stem])
            rgb = self.orig[stem][..., :3].copy()
            alpha = self.orig[stem][..., 3].copy() if self.orig[stem].shape[-1] == 4 else None
        else:
            src = os.path.join(self.ex, e.file)
            with open(src, 'rb') as f:
                png = f.read()
            rgb, alpha = pipeline.read_png(src)
        h, w = rgb.shape[:2]
        # world and liquid textures tile; a picture that doesn't (`tile=0`: a quarter of a floor
        # medallion) is padded mirrored, and its edges aren't blended into each other. A strip that
        # repeats only top to bottom (`tile=y`, M89) is padded mirrored at its sides and only its
        # top and bottom are blended; the later stages' small blurs still wrap
        wrap = p.get('tile', 1) != 0
        pad_wrap = 'y' if p.get('tile') == 'y' else wrap
        m, ph, pw = self._geometry(stem)
        gw, gh = gen_size(pw, ph, pixels=GEN_PIXELS * self._gen_scale(stem))
        seed = self.seed_of(stem)
        hero = self.plan.hero.get(stem)
        prompt = PROMPT_A[tier].format(desc=self.description(stem), noun=p['noun'])
        ref, ref_hash = None, None
        if hero:
            prompt += PROMPT_REF.format(noun=p['noun'])
            with open(self._a_file(hero), 'rb') as f:     # a part's: its source's, and which part
                ref_hash = hashlib.sha1(f.read() + (hero.encode() if self._part_of(hero) else b'')).hexdigest()
        models = self.classes['models']
        a_key = _key(png, {'prompt': prompt, 'gen': [self.classes['redraw'][k] for k in ('generator', 'text_encoder', 'vae')] + [GEN],
                           'seed': seed, 'size': [gw, gh], 'upscaler': models['upscaler'], 'wrap': pad_wrap, 'ref': ref_hash})
        idx, names, values = materials.texel_materials(rgb, alpha, self.palette, res.regions, p, self.mtab)
        # which texel is which material, not only the materials' names: moving gold from one ramp
        # to another must redo the stages (the code review's)
        stage_key = _key(b'', {'v': REDRAW_VERSION, 'tier': tier, 'params': p, 'maps': [models['normal'], models['roughness']],
                               'front': self.front, 'palette': self.palette is not None, 'materials': [names, values],
                               'texels': hashlib.sha1(idx.tobytes()).hexdigest(), 'alpha': e.alpha, 'cavity': materials.CAVITY})
        maps = p['maps'] and tier not in AS_DRAWN
        want = list(MAPS if maps else MAPS[:1])
        old = self.state.get(stem, {})
        # the model's image too: a hero's is its members' reference
        have = all(os.path.exists(self._path('work', stem, s)) for s in want + ['_A.png'])
        if not force and not reuse and have and old.get('a_key') == a_key and old.get('stage_key') == stage_key:
            return dict(old, skipped=True)
        bled = pipeline.bleed(rgb, alpha, m)        # what the model saw: no black under the holes
        padded = pipeline.pad(bled, m, pad_wrap, even=True)
        assert padded.shape[:2] == (ph, pw)
        apath = self._path('work', stem, '_A.png')
        if os.path.exists(apath) and (reuse or (old.get('a_key') == a_key and not force)):
            # an earlier run's image (--reuse, or only the stages changed): its key and time are
            # what it was made from, not what the row says now
            a_img = np.asarray(Image.open(apath).convert('RGB'))
            seconds, a_key = old.get('seconds'), old.get('a_key', a_key)
        else:
            if hero:
                ref = self._hero_tile(hero)
            a_img, ta = self._edit(padded, prompt, seed, gw, gh, ref)
            self._write('work', stem, '_A.png', pipeline.png_bytes(a_img))
            seconds = round(ta, 1)
        big = np.asarray(Image.fromarray(a_img).resize((pw * 4, ph * 4), Image.LANCZOS))
        h4, w4, m4 = 4 * h, 4 * w, 4 * m
        if p.get('mirror') == 'x':
            big = mirror_x(big, m4, w4)
        tile_of = ((lambda b: blend_seams(b, m4, h4, w4, x=pad_wrap is True)) if wrap
                   else (lambda b: np.ascontiguousarray(b[m4:m4 + h4, m4:m4 + w4])))
        broad_drawn = broad_step(tile_of(big))
        # the broad light out on the whole padded drawing, where the falloff is smooth and doesn't
        # wrap; the seams are blended after it (on the tile alone it doubled the seams, M68)
        if tier not in NO_LIGHT_GUARD:
            big = light_guard(padded, big)
        lit = tile_of(big)
        a4 = pipeline.upscale_alpha(alpha, w4, h4, e.alpha) if alpha is not None else None
        mask = (a4 > 0) if a4 is not None else None
        W = materials.weights(idx, len(values), 4, wrap, guide=(lit.astype(np.float64) @ LUM) / 255.0)
        info = {'a_key': a_key, 'stage_key': stage_key, 'tier': tier, 'class': res.cls, 'size': [w4, h4], 'gen_size': [gw, gh],
                'seconds': seconds, 'seed': seed, 'hero': hero, 'materials': [n for i, n in enumerate(names) if W[i].any()]}
        r = max(4, min(h4, w4) // 12)
        alb, normal, rough_raw, cz = lit, None, None, 0.0
        if maps:
            if self.maps is None:
                self.maps = pipeline.Maps(os.path.join(self.comfy.home, 'models', 'pbrify'), models)
            normal = pipeline.finish_normal(self.maps.run('normal', lit, pad_wrap), True)   # PBRify's are DirectX (M38)
            rough_raw = self.maps.run('roughness', lit, pad_wrap)
            _, info['light_dir_before'], info['light_all_before'] = shading_fit(lit, normal, r, mask, wrap)
            alb, c = take_light_out(lit, normal, r, self.front, mask, wrap)
            cz = float(c[2])
            info['shade_fit'] = [round(float(v), 2) for v in c]
            _, info['light_dir_after'], info['light_all_after'] = shading_fit(alb, normal, r, mask, wrap)
        info['broad_drawn'] = broad_drawn
        target, whole = materials.targets(rgb, alpha, idx, values)
        floor, _ = materials.targets(rgb, alpha, idx, values, plain=True)     # a metal's no-clip cap stops here at the lowest
        alb, gains = materials.match(alb, a4, W, values, target, whole, contrast=True, floor=floor)
        info['gains'] = [round(g, 3) for i, g in enumerate(gains) if W[i].any()]
        info['target'] = whole          # the albedo's mean linear luminance wanted (finish's _rebalance)
        # the colors after the brightness: darkening scales Oklab's a and b with the lightness, so a
        # guard before it would hand the original's chroma to a lighter color (rtex324's robe lost a
        # third of it); every tier: lava's average color lights its room. The guard moves the
        # luminance a little (a and b at a fixed L): the materials' gains put it back on the targets.
        info['drift_before'] = color_drift(bled, alb)
        alb = color_guard(bled, alb, *COLOR_GUARD[tier], wrap, mask)
        alb, _ = materials.match(alb, a4, W, values, target, whole, contrast=False, floor=floor)
        special =special_mask(rgb, self.palette) if tier not in AS_DRAWN else None
        if special is not None:
            if special.mean() <= SPECIAL_MAX:
                alb = keep_special(alb, bled, special, wrap)
            info['special_texels'] = int(special.sum())
        self._write('work', stem, '.png', pipeline.png_bytes(np.dstack([alb, a4]) if a4 is not None else alb))
        if maps:
            rough = materials.roughness(rough_raw, W, values, mask)
            surf = materials.surface(alb, W, mask) if tier in materials.CAVITY_TIERS else np.ones(rough.shape)
            rough = 1.0 - surf * (1.0 - rough)
            occ = materials.occlusion(normal, cz, surf)
            met = materials.metallic(W, values)
            self._write('work', stem, '_n.png', pipeline.png_bytes(normal))
            self._write('work', stem, '_orm.png', pipeline.png_bytes(pipeline.make_orm(rough, met, occ)))
            info['cavity_share'] = float((surf < 0.5).mean())
            info['occlusion_mean'] = float(occ.mean())
        # the .mat: a metal class with parts that aren't metal takes the dielectric specular (metals
        # ignore it, M43's 0.04 keeps the rest from a grey veil)
        pm = dict(p)
        present = [values[i] for i in range(len(values)) if W[i].any()]
        if pm['metallic'] >= 0.5 and any(v['metallic'] < 0.5 for v in present):
            pm['specular'] = self.classes['defaults']['specular']
        mat = pipeline.mat_text(types.SimpleNamespace(params=pm, cls=res.cls, description=res.description))
        info['mat'] = mat.replace('(story 5.8)', f'(story 9.4, {tier})') if mat else None
        info.update({
            'lum_ratio': pipeline.mean_linear_luminance(alb, a4) / max(pipeline.mean_linear_luminance(rgb, alpha), 1e-9),
            'seam_orig': seam_score(rgb, 'y' if pad_wrap == 'y' else 'xy'),
            'seam': seam_score(alb, 'y' if pad_wrap == 'y' else 'xy'),
            'repeats': bool(wrap) and stem not in self.wholes,     # verify's seam check (the heroes page's red)
            'broad_orig': broad_step(rgb),
            'broad': broad_step(alb),
            'drift': color_drift(bled, alb),
            'layout': layout_kept(bled, alb, materials.ratio_map(rgb, idx, values)),
            'dark20_ratio': dark_fraction(alb, mask=mask) / max(dark_fraction(np.asarray(Image.fromarray(rgb).resize((w4, h4), Image.NEAREST)), mask=mask), 1e-6),
            'files': want,
        })
        info = {k: (round(v, 4) if isinstance(v, float) and k != 'target' else v) for k, v in info.items()}
        self.state[stem] = info
        self._save()
        return info

    def _draw_skin(self, stem, force=False, reuse=False):
        """A skin (9.6; DECISIONS M90-): the atlas drawn as the world textures are, around its model.
        The model's pieces (skins.Atlas) are the texels that count: the guards blur within them, the
        light's fit and the materials' statistics read them only. A row's `mirror=+y` or `-y`
        copies that side's paint onto its mirror pieces, on the original before the model sees it
        and on the drawing after (the model doesn't keep the symmetry); `pieces=` gives pieces a
        material over their ramps' (the archer's hood and his armour share Raven's ramps). Then
        each seam's two sides are pulled together (skins.blend_seams: the albedo, the roughness, the
        normal map by its tilts; the _orm made after), the glowing texels' `_e` written (`glow=`, GLOW by default; 0
        none), and every texel outside the pieces given its nearest piece's (the gutter)."""
        e, res, at = self.entries[stem], self.res[stem], self.atlas[stem]
        p, tier = res.params, res.tier
        keep = p.get('mirror')
        if keep not in (None, '+y', '-y'):
            raise ValueError(f"{stem}: mirror={keep}: a skin's is mirror=+y or mirror=-y (the side of the model whose paint both sides get)")
        src = os.path.join(self.ex, e.file)
        with open(src, 'rb') as f:
            png = f.read()
        rgb, alpha = pipeline.read_png(src)
        h, w = rgb.shape[:2]
        raven = rgb
        if keep:
            if len(self.plan.group[stem]) > 1:
                raise ValueError(f"{stem}: mirror=: it shares texels with {', '.join(x for x in self.plan.group[stem] if x != stem)} (a set), which the mirrored side no longer would")
            rgb = skins.original(at, rgb, alpha, keep)       # the corrected original: what the model sees and the stages compare with
        isl1 = at.mask(1)
        op1 = isl1 if alpha is None else isl1 & (alpha > 0)
        isl_alpha = np.where(op1, 255, 0).astype(np.uint8)
        m, ph, pw = self._geometry(stem)
        gw, gh = gen_size(pw, ph, pixels=GEN_PIXELS * self._gen_scale(stem))
        seed = self.seed_of(stem)
        prompt = SKIN_PROMPTS.get(p.get('detail'), PROMPT_A['skin']).format(desc=self.description(stem), noun=p['noun'])
        models = self.classes['models']
        geo = at.geometry()
        a_key = _key(png, {'prompt': prompt, 'gen': [self.classes['redraw'][k] for k in ('generator', 'text_encoder', 'vae')] + [GEN],
                           'seed': seed, 'size': [gw, gh], 'upscaler': models['upscaler'], 'wrap': False, 'pad': m,
                           'mirror': keep and [keep, geo, MIRROR_VERSION]})
        idx, names, values = materials.texel_materials(rgb, isl_alpha, self.palette, res.regions, p, self.mtab)
        idx, names, values = materials.piece_materials(idx, names, values, at.ids(1), p.get('pieces'), self.mtab, stem, len(at.islands),
                                                       None if self.palette is None else labels.texel_ramps(rgb, self.palette))
        special, share = skin_special(raven, op1, isl1, self.palette, p.get('eyes'), stem)
        glow = float(p.get('glow', GLOW))
        glowing = special is not None and glow > 0
        stage_key = _key(b'', {'v': REDRAW_VERSION, 'skin': SKIN_VERSION, 'tier': tier, 'params': p, 'maps': [models['normal'], models['roughness']],
                               'front': self.front, 'palette': self.palette is not None, 'materials': [names, values],
                               'texels': hashlib.sha1(idx.tobytes()).hexdigest(), 'alpha': e.alpha, 'cavity': materials.CAVITY,
                               'model': geo, 'glow': glow if glowing else 0})
        want = list(MAPS) + (['_e.png'] if glowing else [])
        old = self.state.get(stem, {})
        have = all(os.path.exists(self._path('work', stem, s)) for s in want + ['_A.png'])
        if not force and not reuse and have and old.get('a_key') == a_key and old.get('stage_key') == stage_key:
            return dict(old, skipped=True)
        # as it is around the pieces, the black too (9.6's spike: the gutter filled, the model drew
        # kneeling figures into the angel statue's pieces and dark rims along them)
        padded = pipeline.pad(pipeline.bleed(rgb, alpha, m), m, False, even=True)
        assert padded.shape[:2] == (ph, pw)
        apath = self._path('work', stem, '_A.png')
        if os.path.exists(apath) and (reuse or (old.get('a_key') == a_key and not force)):
            a_img = np.asarray(Image.open(apath).convert('RGB'))
            seconds, a_key = old.get('seconds'), old.get('a_key', a_key)
        else:
            a_img, ta = self._edit(padded, prompt, seed, gw, gh)
            self._write('work', stem, '_A.png', pipeline.png_bytes(a_img))
            seconds = round(ta, 1)
        k = 4
        h4, w4, m4 = k * h, k * w, k * m
        big = np.asarray(Image.fromarray(a_img).resize((pw * k, ph * k), Image.LANCZOS)).copy()
        if keep:
            big, _ = at.mirror(big, keep, k, m4, m4)
        isl4 = at.mask(k)
        a4 = pipeline.upscale_alpha(alpha, w4, h4, e.alpha) if alpha is not None else None
        op4 = isl4 & (a4 > 0) if a4 is not None else isl4
        inside = np.zeros(big.shape[:2], bool)
        inside[m4:m4 + h4, m4:m4 + w4] = op4
        # the original with its gutter and holes filled: what the guards compare with (no black
        # blurred in: the imp's wings came out half as bright around their holes)
        filled = skins.gutter(rgb, op1)
        big = light_guard(pipeline.pad(filled, m, False, even=True), big, SKIN_GUARD, inside=inside)
        lit = np.ascontiguousarray(big[m4:m4 + h4, m4:m4 + w4])
        a4m = np.where(op4, 255, 0).astype(np.uint8)
        flat = materials.skin_values(values)
        target, whole = materials.targets(rgb, isl_alpha, idx, flat)
        floor, _ = materials.targets(rgb, isl_alpha, idx, flat, plain=True)
        col, gw4 = skins.glow_layer(at, raven, special, k, keep) if special is not None else (None, None)

        def toned(img, W):
            # the albedo: the drawing in Raven's tone (skins.drawn_albedo, M97); no contrast (the world's
            # 1.5 deepened every recess) and no albedo_ratio over 1 but a metal's (M75)
            a = skins.drawn_albedo(filled, img, k, op4, full=p.get('tone') != 'limited', glow=gw4, mats=(materials.fill_holes(idx, False), W))
            return materials.match(a, a4m, W, flat, target, whole, contrast=False, floor=floor)

        def shares(img):
            return materials.weights(idx, len(values), k, False, guide=(img.astype(np.float64) @ LUM) / 255.0)

        W = shares(lit)
        # faces the model took for the background, black in the finished tone too: the original's own paint (M98)
        lit, gone = skins.put_back(filled, lit, op1, k, seen=toned(lit, W)[0])
        if gone:
            W = shares(lit)
        info = {'a_key': a_key, 'stage_key': stage_key, 'tier': tier, 'class': res.cls, 'size': [w4, h4], 'gen_size': [gw, gh],
                'seconds': seconds, 'seed': seed, 'hero': None, 'materials': [n for i, n in enumerate(names) if W[i].any()],
                'mirror': keep, 'put_back': gone, 'pieces': len(at.islands), 'seams': len(at.seams())}
        r = max(4, min(h4, w4) // 12)
        if self.maps is None:
            self.maps = pipeline.Maps(os.path.join(self.comfy.home, 'models', 'pbrify'), models)
        normal = pipeline.finish_normal(self.maps.run('normal', lit, False), True)     # PBRify's are DirectX (M38)
        rough_raw = self.maps.run('roughness', lit, False)
        c, info['light_dir_before'], info['light_all_before'] = shading_fit(lit, normal, r, op4, False)
        info['drift_before'] = color_drift(filled, lit)
        unlit, c = take_light_out(lit, normal, r, self.front, op4, False)
        info['shade_fit'] = [round(float(v), 2) for v in c]
        alb, gains = toned(unlit, W)
        info['gains'] = [round(g, 3) for i, g in enumerate(gains) if W[i].any()]
        info['target'] = whole
        if special is not None:
            if share <= SPECIAL_MAX:        # eyes, gems: as Raven drew them; larger: the drawing's shapes
                m_ = np.clip(_smooth(gw4, k // 2, False) * 1.5, 0, 1)[..., None]
                alb = np.clip(np.round(alb * (1 - m_) + col * m_), 0, 255).astype(np.uint8)
            else:
                alb = skins.drawn_glow(alb, unlit, col, gw4, k)
            info['special_texels'] = int(special.sum())
        info['layout'] = layout_kept(filled, alb, materials.ratio_map(rgb, idx, values), op1)
        pieces = skins.piece_layout(rgb, alb, at.ids(1), k)
        info['piece_layout_min'] = min(pieces.values()) if pieces else None
        info['piece_layout_low'] = sorted(i for i, v in pieces.items() if v < skins.PIECE_LOW)
        # the seams: each one's two sides pulled together where Raven's paint and the material go on
        # across it (the albedo, the normal map, the roughness model's output), then the _orm from them
        agree = {'orig': filled, 'mat': materials.fill_holes(idx, False)}
        inner = max(skins.inner_step(alb, op4), 1e-9)
        # (SEAM_PASSES times: where seams meet, at corners and along thin strips, one pass pulls a
        # texel toward each seam's average and leaves a step; the passes converge)
        rough_raw = rough_raw.astype(np.float64)
        for i in range(SEAM_PASSES):
            alb, s0, s1 = skins.blend_seams(alb, at, k, **agree)
            normal, n0, n1 = skins.blend_seams(normal, at, k, normal=True, **agree)
            rough_raw, _, _ = skins.blend_seams(rough_raw, at, k, **agree)
            if i == 0:
                info['seam_before'], info['normal_seam_before'] = s0 / inner, n0
        info['seam'], info['normal_seam'] = s1 / inner, n1
        # the brightness it reached, not the one wanted: a metal's gain stops before it clips, and a
        # set's _rebalance made that shortfall up on the texels a skin drew itself (the red gem 4x)
        info['target'] = float(((alb.astype(np.float64) / 255.0) ** pipeline.GAMMA @ pipeline.LUM)[op4].mean())
        big4 = np.asarray(Image.fromarray(filled).resize((w4, h4), Image.BICUBIC))
        info['seam_orig'] = skins.seam_steps(big4, at, k, **agree) / max(skins.inner_step(big4, isl4), 1e-9)
        rough = materials.roughness(rough_raw, W, values, op4)
        surf = materials.surface(alb, W, op4)
        rough = 1.0 - surf * (1.0 - rough)
        occ = materials.occlusion(normal, float(c[2]), surf)
        orm = pipeline.make_orm(rough, materials.metallic(W, values), occ)
        info['cavity_share'] = float((surf < 0.5)[op4].mean())
        info['occlusion_mean'] = float(occ[op4].mean())
        out = {'.png': skins.gutter(alb, isl4), '_n.png': skins.gutter(normal, isl4), '_orm.png': skins.gutter(orm, isl4)}
        if glowing:
            # the glowing texels' own color (Raven's, above), a soft edge
            out['_e.png'] = skins.gutter(np.clip(np.round(alb * gw4[..., None]), 0, 255).astype(np.uint8), isl4)
        if a4 is not None:
            out['.png'] = np.dstack([out['.png'], a4])
        for suf, im in out.items():
            self._write('work', stem, suf, pipeline.png_bytes(im))
        pm = dict(p)
        present = [values[i] for i in range(len(values)) if W[i].any()]
        if pm['metallic'] >= 0.5 and any(v['metallic'] < 0.5 for v in present):
            pm['specular'] = self.classes['defaults']['specular']
        if glowing:
            pm['emissive'] = glow
        mat = pipeline.mat_text(types.SimpleNamespace(params=pm, cls=res.cls, description=res.description))
        info['mat'] = mat.replace('(story 5.8)', f'(story 9.6, {tier})') if mat else None
        info.update({
            'lum_ratio': pipeline.mean_linear_luminance(alb, a4m) / max(pipeline.mean_linear_luminance(rgb, isl_alpha), 1e-9),
            'repeats': False,
            'drift': color_drift(filled, alb),
            'dark20_ratio': dark_fraction(alb, mask=op4) / max(dark_fraction(np.asarray(Image.fromarray(rgb).resize((w4, h4), Image.NEAREST)), mask=op4), 1e-6),
            'files': want,
        })
        info = {k_: (round(v, 4) if isinstance(v, float) and k_ != 'target' else v) for k_, v in info.items()}
        self.state[stem] = info
        self._save()
        at.forget()
        return info

    def _cut(self, stem, force=False, reuse=False):
        """A crop's or a whole's piece's work\\ files: its region of its source's drawing (groups.py,
        M81), its .mat the source's; skipped where the source's drawing and the place are as before."""
        src, y, x = self._part_of(stem)
        self.draw(src, force, reuse)
        st, e, k = self.state[src], self.entries[stem], 4
        a_key = _key(b'', {'part_of': src, 'at': [y, x], 'from': st['a_key']})
        stage_key = _key(b'', {'part_of': src, 'at': [y, x], 'from': st['stage_key']})
        old = self.state.get(stem, {})
        if (not force and old.get('a_key') == a_key and old.get('stage_key') == stage_key
                and all(os.path.exists(self._path('work', stem, f)) for f in st['files'])):
            return dict(old, skipped=True)
        cut = {}
        for f in st['files']:
            im = _rgba(self._path('work', src, f))
            cut[f] = np.ascontiguousarray(im[k * y:k * (y + e.h), k * x:k * (x + e.w)])
            self._write('work', stem, f, pipeline.png_bytes(cut[f]))
        res = self.res[stem]
        # measured against what it was drawn as: a whole's piece, its region of the picture (where
        # it overlaps another piece the other's, M86)
        o = self.orig[src][y:y + e.h, x:x + e.w] if src in self.wholes else self.orig[stem]
        rgb, alpha = (o[..., :3], o[..., 3]) if o.shape[-1] == 4 else (o, None)
        idx, _, values = materials.texel_materials(rgb, alpha, self.palette, res.regions, res.params, self.mtab)
        alb = cut['.png'][..., :3]
        bled = pipeline.bleed(rgb, alpha, pipeline.margin_for(e.w, e.h))
        info = {'a_key': a_key, 'stage_key': stage_key, 'part_of': src, 'at': [y, x], 'tier': res.tier, 'class': res.cls,
                'hero': None, 'seed': st.get('seed'), 'seconds': None, 'materials': st.get('materials', []), 'gains': st.get('gains', []),
                'mat': st.get('mat'), 'files': st['files'], 'size': [k * e.w, k * e.h], 'target': st.get('target'),
                'seam_orig': round(seam_score(rgb), 4), 'seam': round(seam_score(alb), 4), 'repeats': False,
                'layout': round(layout_kept(bled, alb, materials.ratio_map(rgb, idx, values)), 4)}
        self.state[stem] = info
        self._save()
        return info

    def finish(self, draw, write):
        """textures\\ from work\\: a set's members unified (its order: the shared texels take the
        earlier member's), a copy its source's files; each with its .mat. Redone where what a
        texture's files come from changed (out_key) or a file is missing."""
        made = 0
        out_key = {}
        for s in draw:
            g = self.plan.group[s]
            j = g.index(s)
            out_key[s] = _key(b'', {'v': FINISH_VERSION, 'from': [[self.state[t]['a_key'], self.state[t]['stage_key']] for t in g[:j + 1]],
                                    **({'rebalance': SKIN_REBALANCE} if s in self.atlas else {})})
        # a set with a join (9.5): every member's files follow the joined texture's finished ones
        # (the joining member's rebalance reaches the members that take its texels)
        joined = lambda g: [(t, self.plan.join[t]) for t in g if t in self.plan.join]
        for s in draw:
            js = joined(self.plan.group[s])
            if js:
                out_key[s] = _key(b'', {'v': FINISH_VERSION, 'own': out_key[s], 'join': [
                    [t, j, list(r), out_key.get(j) or self.state.get(j, {}).get('out_key')] for t, (j, r) in js]})
        for s in write:
            r = self.plan.rep[s]
            out_key.setdefault(s, _key(b'', {'v': FINISH_VERSION, 'copy': out_key[r]}))

        def current(s):
            st, src = self.state.get(s, {}), self.state[self.plan.rep[s]]
            want = src['files'] + (['.mat'] if src.get('mat') else [])
            return (st.get('out_key') == out_key[s] and all(os.path.exists(self._path('textures', s, f)) for f in want)
                    and not any(os.path.exists(self._path('textures', s, f)) for f in STALE if f not in want))
        done = set()
        # sets with a join last: the joined textures' files first (9.5)
        for s in sorted(draw, key=lambda s: bool(joined(self.plan.group[s]))):
            g = self.plan.group[s]
            if g[0] in done:
                continue
            done.add(g[0])
            if all(current(t) for t in g):
                continue
            js = dict(joined(g))
            targets = sorted({j for j, _ in js.values()})
            files = [f for f in MAPS + ('_e.png',) if all(f in self.state[t]['files'] for t in g + targets)]
            skin = any(t in self.atlas for t in g)
            if len(g) == 1 and not js:
                for f in files:
                    self._copy(self._path('work', s, f), self._path('textures', s, f))
            else:
                # the albedo first in each list: unify's scale() rebalances it
                files = ['.png'] + [f for f in files if f != '.png'] if '.png' in files else files
                ims = {t: [_rgba(self._path('work', t, f)) for f in files] for t in g}
                ims.update({t: [_rgba(self._path('textures', t, f)) for f in files] for t in targets})
                origs = {t: self.orig[t] for t in g + targets}
                uni, factors = groups.unify(g, origs, ims, 4, groups.tiles(self.res, g),
                                            files.index('_n.png') if '_n.png' in files else None,
                                            (lambda j, own, comp: self._rebalance(g[j], own, comp)) if '.png' in files else None,
                                            plan_joins(self.plan, g, self.orig, self.palette), holes=not skin)
                for t in g:
                    self.state[t]['rebalance'] = round(factors.get(t, 1.0), 3)
                    if t in self.atlas:
                        # a skin's gutter from its pieces as they are now (9.6): the texels around
                        # them are its own, but its pieces' edges may have changed
                        isl = self.atlas[t].mask(4)
                        uni[t] = [np.dstack([skins.gutter(im[..., :3], isl), im[..., 3:]]) if im.shape[-1] == 4 else skins.gutter(im, isl)
                                  for im in uni[t]]
                for t in g:
                    for f, im in zip(files, uni[t]):
                        if f == '.png' and im.shape[-1] == 4 and self.entries[t].alpha == 'coverage':
                            im[..., 3] = np.where(im[..., 3] >= 128, 255, 0)
                        self._write('textures', t, f, pipeline.png_bytes(im))
                    for f in self.state[t]['files']:
                        if f not in files:      # a map only some members have: as it is
                            self._copy(self._path('work', t, f), self._path('textures', t, f))
            for t in g:
                self._finish_one(t, t, out_key[t])
                made += 1
        for s in write:
            r = self.plan.rep[s]
            if r != s and not current(s):
                for f in self.state[r]['files']:
                    self._copy(self._path('textures', r, f), self._path('textures', s, f))
                self._finish_one(s, r, out_key[s])
                made += 1
        self._save()
        return made

    def _rebalance(self, t, own, comp):
        """A set member's brightness after unify (groups.unify's scale): the factor for its own
        drawing that brings the whole, its own texels and those it takes from earlier members, to
        its brightness target again. Its gain was for its whole drawing, and the texels it shares
        now carry another member's: without this the brightest frame of a rune's pulse came out
        at 0.66 of its target. own: its own texels' weight; comp: the albedo so far."""
        y = _lin(comp[..., :3]) @ LUM
        op = (comp[..., 3] > 0) if comp.shape[-1] == 4 else np.ones(y.shape, bool)
        if t in self.atlas:         # a skin's target is its pieces' (9.6)
            op = op & self.atlas[t].mask(4)
        mine = float((own * y)[op].mean())
        if mine <= 0:
            return 1.0
        # a skin's own texels are one part of it (a gem in the setting it shares), not a light's pulse
        lo, hi = SKIN_REBALANCE if t in self.atlas else (0.25, 4.0)
        return float(np.clip(1.0 + (self.state[t]['target'] - float(y[op].mean())) / mine, lo, hi))

    def _finish_one(self, s, r, key):
        """The .mat (the source's: a copy has its label) and no file an earlier run made that this one doesn't."""
        st = self.state[r]
        want = st['files'] + (['.mat'] if st.get('mat') else [])
        if st.get('mat'):
            self._write('textures', s, '.mat', st['mat'])
        for suf in STALE:
            p = self._path('textures', s, suf)
            if suf not in want and os.path.exists(p):
                os.remove(p)
        if s != r:
            self.state[s] = {'copy_of': r, 'files': st['files'], 'mat': st.get('mat')}
        self.state[s]['out_key'] = key

    def write_alone(self, stem):
        """textures\\ from work\\ for one texture as it drew itself, without its set (a hero
        candidate: unify would need every member's drawing)."""
        st = self.state[stem]
        for f in st['files']:
            self._copy(self._path('work', stem, f), self._path('textures', stem, f))
        self._finish_one(stem, stem, 'alone')
        self._save()

    def run(self, stems, force=False, reuse=False):
        self.memo = {}
        draw, write = self.plan.closure(stems)
        extra = len(set(write) - set(stems))
        self.log(f"redraw: {len(stems)} selected" + (f", {extra} more for their sets, copies and heroes" if extra else '')
                 + f": {len(draw)} to draw, {len(write)} to write")
        made = skipped = 0
        for i, s in enumerate(draw, 1):
            info = self.draw(s, force, reuse)
            if info.get('skipped'):
                skipped += 1
                self.log(f"[{i}/{len(draw)}] {s}: unchanged")
                continue
            made += 1
            g = self.plan.group[s]
            if info.get('part_of'):
                src = info['part_of']
                self.log(f"[{i}/{len(draw)}] {s}: cut from {src} at {info['at'][0]},{info['at'][1]} (seed {info['seed']}"
                         + (', drawn now' if not self.memo.get(src, {}).get('skipped') else '') + f"), layout {info['layout']}, seam {info['seam']}")
                continue
            self.log(f"[{i}/{len(draw)}] {s}: {info['tier']}, {info['class']}"
                     + (f", set of {len(g)} ({g[0]}'s seed)" if len(g) > 1 else '') + (f", hero {info['hero']}" if info['hero'] else '')
                     + f", {'+'.join(info['materials'])}, gains {info['gains']}, layout {info['layout']}, seam {info['seam']}"
                     + (f" (original {info['seam_orig']})" if info['seam'] > 2 else '')
                     + (f", {info['seconds']} s" if info['seconds'] is not None else ', model image reused'), )
        written = self.finish(draw, write)
        return made, skipped, written


# -- the sheet -----------------------------------------------------------------

def cmd_sheet(a):
    """One PNG per texture: the original (4x, nearest), the 5.8 pack (--base), and per pack its
    model image (padding included), the albedo, the normal and the albedo tiled 2x2, the numbers
    under the albedo. Albedos are shown as they are: as dark as Hexen II's (--lift brightens the
    view only)."""
    from PIL import ImageDraw
    import texpack
    ex = a.export or texpack.default_export()
    entries = pipeline.load_export(ex)
    classes = manifest.load_classes(os.path.join(HERE, 'classes.toml'))
    rows = manifest.load_manifest(a.manifest)
    packs = [p.split('=', 1) for p in a.packs.split(',')]
    os.makedirs(a.out, exist_ok=True)
    H = a.height

    def show(img, nearest=False, lift=False):
        k = H / img.height
        img = img.resize((max(1, int(img.width * k)), H), Image.NEAREST if nearest else Image.LANCZOS)
        if lift and a.lift != 1.0:
            img = Image.fromarray(_enc(_lin(np.asarray(img)) * a.lift))
        return img
    for stem in a.stems.split(','):
        e = entries[stem]
        res = manifest.resolve(stem, e.kind, rows, classes)
        cols = [('original', show(Image.open(os.path.join(ex, e.file)).convert('RGB'), True, True), '')]
        if a.base and os.path.exists(os.path.join(a.base, 'textures', stem + '.png')):
            cols.append(('5.8 pack', show(Image.open(os.path.join(a.base, 'textures', stem + '.png')).convert('RGB'), lift=True), ''))
        for name, path in packs:
            meas = {}
            for mp in (os.path.join(path, '.texpack', 'redraw.json'), os.path.join(path, 'measure.json')):    # 9.4's, 9.1's
                if os.path.exists(mp):
                    with open(mp) as f:
                        meas = json.load(f).get(stem, {})
                    break
            note = ' '.join(f"{k.replace('_ratio', '')}={meas[k]}" for k in ('light_dir_after', 'seam', 'drift', 'layout', 'dark20_ratio') if meas.get(k) is not None)
            for p, label, lift in ((os.path.join(path, 'work', stem + '_A.png'), 'model', False),
                                   (os.path.join(path, 'textures', stem + '.png'), 'albedo', True),
                                   (os.path.join(path, 'textures', stem + '_n.png'), 'normal', False),
                                   (os.path.join(path, 'textures', stem + '_orm.png'), 'orm', False)):
                if os.path.exists(p):
                    cols.append((f'{name} {label}', show(Image.open(p).convert('RGB'), lift=lift), note if label == 'albedo' else ''))
            p = os.path.join(path, 'textures', stem + '.png')
            if os.path.exists(p) and e.kind != 'skin':
                im = Image.open(p).convert('RGB')
                t = Image.new('RGB', (im.width * 2, im.height * 2))
                for dx in (0, 1):
                    for dy in (0, 1):
                        t.paste(im, (dx * im.width, dy * im.height))
                cols.append((f'{name} tiled', show(t, lift=True), ''))
        W = sum(c[1].width + 6 for c in cols) + 6
        img = Image.new('RGB', (W, H + 52), (32, 32, 32))
        d = ImageDraw.Draw(img)
        d.text((6, 4), f"{stem}  [{res.tier}, {res.cls}, {res.regions}]  {res.description[:150]}"
               + (f"   (albedos and originals shown x{a.lift:g} brighter)" if a.lift != 1.0 else ''), fill=(255, 255, 0))
        x = 6
        for label, im, note in cols:
            d.text((x, 18), label, fill=(200, 200, 200))
            img.paste(im, (x, 32))
            if note:
                d.text((x, 34 + H), note, fill=(150, 220, 150))
            x += im.width + 6
        img.save(os.path.join(a.out, stem.replace('/', '_').replace('#', '_') + '.png'))
    print(f"redraw sheet: {a.out}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('sheet', help='a comparison PNG per texture (texpack.py run makes the packs)')
    p.add_argument('--packs', required=True, help='name=folder,name=folder')
    p.add_argument('--stems', required=True)
    p.add_argument('--base', help='the 5.8 pack to show beside them')
    p.add_argument('--out', required=True)
    p.add_argument('--export')
    p.add_argument('--manifest', default=os.path.join(HERE, 'materials.csv'))
    p.add_argument('--height', type=int, default=320)
    p.add_argument('--lift', type=float, default=1.0, help='brighten the albedos and originals on the sheet (linear factor)')
    p.set_defaults(fn=cmd_sheet)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == '__main__':
    sys.exit(main())
