"""texpack's skins and their models (story 9.6; docs/hexenlicht/PLAN.md section 8, DECISIONS M53):
a skin is an atlas, the model's pieces laid out flat on black, and only the model says which
texels belong to which piece and which pieces meet on it. From the model's triangles (mdlview.py's
reader):

  islands   the pieces: triangles that touch in the atlas; the texels a triangle covers (with half
            a texel's reach) at any scale, as a mask or an island id per texel;
  seams     a model edge whose two triangles lie in different places of the atlas (the front half
            and the back half, an arm and the body): both sides pulled to their average at the edge,
            fading over a band into each, so the detail stays and the step goes; colors and
            the roughness as values (the _orm is made after), the normal map by its tilts along and across the edge (the two pieces
            are often laid out in opposite directions, so the same color means another direction);
  mirrors   pieces Raven laid out as mirror images in the atlas (within half a texel) on the two
            sides of the model, and pieces symmetric in themselves: the paint of one side copied
            onto the other (`mirror=+y` or `-y`, an opt-in per model: the archer's face plate and
            hood halves differ in 13 and 9 % of their texels, M53);
  gutter    the texels outside the islands take the nearest island texel's value, every map, so
            the filtering and the mips never mix in the black.

Model space as the game's: +x the model's front, +y its left, +z up. Atlas coordinates in texels of
the scale given, (x right, y down), a texel's centre at +0.5 (gl_mesh.c's s + 0.5).
"""
import collections

import numpy as np
from scipy import ndimage

SLACK = 0.5         # a texel within this many texels of a triangle is the triangle's (the edge's texels are both sides')
MIRROR_TOL = 0.5    # a mirror pair's corners at most this far (texels, mean) from their partners' mirror images
SIDE = 0.05         # a piece symmetric in itself must reach this far (of the model's width) to both sides
PIECE_LOW = 0.3     # a piece's layout kept under this: a note (9.6's spike: thin strips such as the archer's bow read -0.2-0.6 in
                    # every drawing, so it can't fail; pieces drawn elsewhere by words fell under 0 in a dozen pieces)


def tri_uv(m, t):
    """A triangle's corners in the atlas, in texels (1x), as the engine: (s + 0.5, t + 0.5), a back
    face's onseam vertex half a skin to the right (mdlview.tri_uv)."""
    front, _, si = m['tris'][t]
    out = []
    for s in si:
        onseam, ss, tt = m['st'][s]
        if not front and onseam:
            ss += m['sw'] // 2
        out.append((ss + 0.5, tt + 0.5))
    return np.array(out, float)


def tri_texels(P, H, W, slack=SLACK):
    """The texel centres within `slack` texels of triangle P (3 x 2, in texels of this scale):
    (ys, xs)."""
    lo = np.floor(P.min(0) - slack).astype(int)
    hi = np.ceil(P.max(0) + slack).astype(int)
    xs, ys = np.meshgrid(np.arange(max(lo[0], 0), min(hi[0] + 1, W)), np.arange(max(lo[1], 0), min(hi[1] + 1, H)))
    xs, ys = xs.ravel(), ys.ravel()
    e1, e2 = P[1] - P[0], P[2] - P[0]
    area2 = e1[0] * e2[1] - e1[1] * e2[0]
    if abs(area2) < 1e-9 or not len(xs):
        return ys[:0], xs[:0]
    px, py = xs + 0.5, ys + 0.5
    s = np.sign(area2)
    inside = np.ones(len(xs), bool)
    for i in range(3):
        a, b = P[i], P[(i + 1) % 3]
        e = b - a
        L = np.hypot(e[0], e[1])
        if L < 1e-9:
            continue
        d = s * (e[0] * (py - a[1]) - e[1] * (px - a[0])) / L       # positive inside
        inside &= d >= -slack
    return ys[inside], xs[inside]


def bilinear(img, x, y):
    """img (h, w[, c]) sampled at texel coordinates (centres at +0.5), clamped to its edges."""
    h, w = img.shape[:2]
    x = np.clip(np.asarray(x, float) - 0.5, 0, w - 1.001)
    y = np.clip(np.asarray(y, float) - 0.5, 0, h - 1.001)
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = x - x0, y - y0
    if img.ndim == 3:
        fx, fy = fx[:, None], fy[:, None]
    g = lambda yy, xx: img[yy, xx].astype(np.float64)     # noqa: E731 (the texels read, not a copy of the image)
    return (g(y0, x0) * (1 - fx) * (1 - fy) + g(y0, x0 + 1) * fx * (1 - fy)
            + g(y0 + 1, x0) * (1 - fx) * fy + g(y0 + 1, x0 + 1) * fx * fy)


class Atlas:
    """A model's triangles in its skins' atlas: islands, seams and mirror pieces. m: mdlview.load's
    model with a few poses (max_frames 8: a seam's two vertices are at the same place in every pose,
    a coincidence in one isn't)."""

    def __init__(self, m):
        self.m = m
        self.sw, self.sh = m['sw'], m['sh']
        self.uv = np.array([tri_uv(m, t) for t in range(len(m['tris']))]).reshape(-1, 3, 2)
        self.vi = np.array([vi for _, vi, _ in m['tris']], int).reshape(-1, 3)
        self.frames = m['frames']
        self.V = m['frames'][0]
        self.islands = self._islands()
        self.island_of = np.zeros(len(self.uv), int)
        for i, ts in enumerate(self.islands):
            self.island_of[ts] = i
        self._seams = None
        self._key = None
        self._mirrors = None
        self._tex = {}
        self._ids = {}
        self._geometry = None

    def geometry(self):
        """A hash of what the seams and mirrors are found from (the triangles, their texture places,
        the poses): two models with one atlas layout but other meshes (Medusa's two) differ."""
        if self._geometry is None:
            import hashlib
            self._geometry = hashlib.sha1(self.uv.tobytes() + self.vi.tobytes()
                                          + b''.join(np.asarray(f, np.float32).tobytes() for f in self.frames)).hexdigest()
        return self._geometry

    def _islands(self):
        parent = list(range(len(self.uv)))

        def find(x):
            while parent[x] != x:
                parent[x] = parent[parent[x]]
                x = parent[x]
            return x
        by = collections.defaultdict(list)
        for t in range(len(self.uv)):
            for p in self.uv[t]:
                by[(round(p[0], 2), round(p[1], 2))].append(t)
        for ts in by.values():
            for t in ts[1:]:
                parent[find(t)] = find(ts[0])
        groups = collections.defaultdict(list)
        for t in range(len(self.uv)):
            groups[find(t)].append(t)
        # the largest first, then by place: numbers that read the same on every run
        isl = sorted(groups.values(), key=lambda ts: (-len(ts), self.uv[ts, :, 1].min(), self.uv[ts, :, 0].min()))
        return [np.array(sorted(ts)) for ts in isl]

    def forget(self):
        """The texel lists kept for one skin's stages dropped (a full run's were some GB)."""
        self._tex.clear()
        self._ids.clear()

    # -- texels -------------------------------------------------------------------

    def texels(self, t, k, H=None, W=None, slack=SLACK, ox=0, oy=0):
        """Triangle t's texels at k times the atlas (in an image H x W whose atlas starts at ox, oy):
        (ys, xs), kept for the next stage."""
        H, W = H or self.sh * k, W or self.sw * k
        key = (t, k, H, W, slack, ox, oy)
        if key not in self._tex:
            ys, xs = tri_texels(self.uv[t] * k + (ox, oy), H, W, slack)
            self._tex[key] = (ys, xs)
        return self._tex[key]

    def ids(self, k=1, slack=SLACK):
        """Per texel at k times the atlas an island's number, -1 outside them; where islands
        overlap (a piece used twice) the later one's."""
        if (k, slack) not in self._ids:
            out = np.full((self.sh * k, self.sw * k), -1, np.int32)
            for t in range(len(self.uv)):
                ys, xs = self.texels(t, k, slack=slack)
                out[ys, xs] = self.island_of[t]
            self._ids[(k, slack)] = out
        return self._ids[(k, slack)].copy()

    def mask(self, k=1, slack=SLACK):
        return self.ids(k, slack) >= 0

    # -- seams ------------------------------------------------------------------

    def _keys(self):
        """Per vertex its place over the poses read (to a hundredth of a unit): a seam's duplicates
        share it, a coincidence in one pose doesn't."""
        if self._key is None:
            F = np.stack(self.frames, 1)            # verts x poses x 3
            self._key = [tuple(np.round(F[v] / 0.01).astype(int).ravel()) for v in range(F.shape[0])]
        return self._key

    def seams(self):
        """[(ta, (pa, qa), ra, tb, (pb, qb), rb)]: a model edge (the same two places in every pose
        read) whose triangles ta and tb put it at different places of the atlas; p, q the edge's
        ends (1x texels, in one order on both sides: the same end of the model's edge first), r
        the third corner (which side is inside)."""
        if self._seams is not None:
            return self._seams
        keys = self._keys()
        edges = collections.defaultdict(list)
        for t in range(len(self.uv)):
            for a, b in ((0, 1), (1, 2), (2, 0)):
                ka, kb = keys[self.vi[t, a]], keys[self.vi[t, b]]
                if ka == kb:
                    continue
                pa, pb = self.uv[t, a], self.uv[t, b]
                ends = (pa, pb) if ka < kb else (pb, pa)
                edges[(ka, kb) if ka < kb else (kb, ka)].append((t, ends, self.uv[t, 3 - a - b]))
        out = []
        for lst in edges.values():
            for i in range(len(lst)):
                for j in range(i + 1, len(lst)):
                    (ta, ea, ra), (tb, eb, rb) = lst[i], lst[j]
                    if np.abs(np.array(ea) - np.array(eb)).max() > 0.01:
                        out.append((ta, ea, ra, tb, eb, rb))
        self._seams = out
        return out

    # -- mirrors ----------------------------------------------------------------

    def mirrors(self, tol=MIRROR_TOL):
        """Pieces laid out as mirror images in the atlas (about a vertical line) that lie on the two
        sides of the model: [('pair', a, b, c), ('self', a, a, c)], c the line's x times 2 (1x
        texels; a texel at x maps to c - x). A pair's islands lie at opposite y and the same x on the
        model (a front and a back half are mirror images in the atlas too, but front and back); a
        piece symmetric in itself reaches both sides."""
        if self._mirrors is not None:
            return self._mirrors
        span = max(np.ptp(self.V[:, 1]), 1e-3)
        corners = [np.unique(np.round(self.uv[ts].reshape(-1, 2), 3), axis=0) for ts in self.islands]
        verts = [self.V[np.unique(self.vi[ts])] for ts in self.islands]
        out, used, late = [], set(), []
        for i in range(len(self.islands)):
            for j in range(i, len(self.islands)):
                if i in used or j in used or len(corners[i]) != len(corners[j]) or len(corners[i]) < 3:
                    continue
                A, B = corners[i], corners[j]
                def off(c, A=A, B=B):       # how far the corners lie from their partners' mirror images
                    Bm = np.stack([c - B[:, 0], B[:, 1]], 1)
                    d = np.sqrt(((A[:, None, :] - Bm[None, :, :]) ** 2).sum(2))
                    return max(d.min(1).mean(), d.min(0).mean())
                c = A[:, 0].mean() + B[:, 0].mean()
                if off(c) > tol:
                    continue
                # Raven mirrored whole texels: with the line on one a mirrored texel is a texel's
                # copy, in the palette, its material and glow with it (the corners' mean, the
                # archer's 279.3 for 279, blurred them: half a plate lost its steel)
                c = min((float(v) for v in range(int(np.floor(c)) - 1, int(np.ceil(c)) + 2)), key=off)
                if i == j:
                    y = verts[i][:, 1]
                    if len(self.islands[i]) < 4:
                        continue
                    if y.min() < -SIDE * span and y.max() > SIDE * span:
                        out.append(('self', i, i, c))
                        used.add(i)
                    elif y.min() < 0 < y.max() and abs(y.min() + y.max()) <= 0.5 * np.ptp(y):
                        # narrow against the model's span but over its middle: a head between wings,
                        # turned a little (the imp's face); a pair of such pieces is a pair first
                        late.append(('self', i, i, c))
                    continue
                ci, cj = verts[i].mean(0), verts[j].mean(0)
                if ci[1] * cj[1] < 0 and abs(ci[1] + cj[1]) <= 0.1 * span and abs(ci[0] - cj[0]) <= 0.1 * span:
                    out.append(('pair', i, j, c))
                    used |= {i, j}
        self._mirrors = out = sorted(out + [m for m in late if m[1] not in used], key=lambda m: m[1])
        return out

    def _plus_y_right(self, i):
        """Whether island i's +y side (the model's left) lies to the right in the atlas."""
        xs, ys = [], []
        for t in self.islands[i]:
            for p, v in zip(self.uv[t], self.vi[t]):
                xs.append(p[0])
                ys.append(self.V[v, 1])
        return np.corrcoef(xs, ys)[0, 1] > 0 if np.std(xs) > 0 and np.std(ys) > 0 else True

    def mirror(self, img, keep, k=1, ox=0, oy=0, sides=None):
        """img with every mirror piece's `keep` side ('+y' or '-y': the model's left or right)
        copied onto the other side, sampled bilinearly. k: img's scale against the atlas; ox, oy
        where the atlas starts in img (a padded image); sides: {mirrors()' a: another side to keep
        for that piece}. Returns a copy and the texels written."""
        out = img.astype(np.float64).copy()
        H, W = img.shape[:2]
        n = 0
        every = keep
        for kind, a, b, c in self.mirrors():
            keep = (sides or {}).get(a, every)
            if kind == 'self':
                keep_right = self._plus_y_right(a) == (keep == '+y')
                for t in self.islands[a]:
                    ys, xs = self.texels(t, k, H, W, ox=ox, oy=oy)
                    right = (xs + 0.5 - ox) > c / 2 * k
                    dst = right != keep_right
                    sx = c * k - (xs[dst] + 0.5 - ox) + ox
                    out[ys[dst], xs[dst]] = bilinear(img, sx, ys[dst] + 0.5)
                    n += int(dst.sum())
                continue
            ya = self.V[np.unique(self.vi[self.islands[a]]), 1].mean()
            src, dst = (a, b) if (ya > 0) == (keep == '+y') else (b, a)
            for t in self.islands[dst]:
                ys, xs = self.texels(t, k, H, W, ox=ox, oy=oy)
                sx = c * k - (xs + 0.5 - ox) + ox
                out[ys, xs] = bilinear(img, sx, ys + 0.5)
                n += len(ys)
        res = np.clip(np.round(out), 0, 255).astype(img.dtype) if img.dtype == np.uint8 else out.astype(img.dtype)
        return res, n


def original(atlas, rgb, alpha=None, keep=None):
    """The original a skin is redrawn from: Raven's, with `mirror=` its kept side on its mirror
    pieces (a texel whose partner lies outside a piece takes the nearest piece texel's). The run
    and verify both take it from here."""
    if not keep:
        return rgb
    pieces = atlas.mask(1)
    m, _ = atlas.mirror(gutter(rgb, pieces if alpha is None else pieces & (alpha > 0)), keep)
    return np.where(pieces[..., None], m, rgb)


# -- the stages ----------------------------------------------------------------

def gutter(img, mask):
    """Every texel outside mask takes the nearest texel inside's value (all channels)."""
    if mask.all() or not mask.any():
        return img
    idx = ndimage.distance_transform_edt(~mask, return_distances=False, return_indices=True)
    return img[idx[0], idx[1]]


def masked_smooth(y, mask, r, smooth):
    """y blurred within mask only (normalized: the black around a piece doesn't darken its edge)."""
    w = mask.astype(np.float64)
    num = smooth(y * w, r)
    den = smooth(w, r)
    return np.where(den > 1e-6, num / np.maximum(den, 1e-6), y)


TONE_SCALE = 8.0        # the drawing's colour and brightness brought to Raven's averaged over this many of his texels
TONE_GAIN = (0.5, 2.0)  # that correction's range per channel with `tone=limited` (GLOW_GAIN without)
GLOSS_SCALE = 2.0       # a highlight: brighter than the drawing's own surroundings over this many of Raven's texels
GLOSS_UP = 1.35         # by at most this much (a soft knee): FLUX paints gloss into its drawings


GLOW_SCALE = 3.0        # the same for a skin's glowing texels, averaged among themselves
GLOW_GAIN = (0.0, 4.0)  # the gain's range per channel there, and for every skin's colour but `tone=limited`'s


def glow_layer(atlas, rgb, special, k, keep=None):
    """A skin's glowing texels at k times: (Raven's colours there, the layer's weight 0-1). rgb,
    special: the original as Raven drew it, NOT mirrored: a mirrored side is resampled, its texels
    no longer the palette's own, and the archer's second eye came out a third of the first's size.
    keep: the row's `mirror=`, done here at k; a mirror piece that glows only on the side that goes
    (the archer's mask) keeps its glowing side."""
    from PIL import Image
    H, W = rgb.shape[0] * k, rgb.shape[1] * k
    col = np.asarray(Image.fromarray(gutter(rgb, atlas.mask(1))).resize((W, H), Image.LANCZOS)).astype(np.float64)
    w = np.asarray(Image.fromarray(special.astype(np.uint8) * 255).resize((W, H), Image.BILINEAR)).astype(np.float64) / 255
    if keep:
        other = {'+y': '-y', '-y': '+y'}[keep]
        ids, sides = atlas.ids(1), {}
        for kind, a, b, c in atlas.mirrors():
            here = np.isin(ids, [a, b]) & special
            if here.any():
                kept, _ = atlas.mirror(here.astype(np.float64), keep)
                if kept[np.isin(ids, [a, b])].max() < 0.5:
                    sides[a] = other
        col, _ = atlas.mirror(col, keep, k, sides=sides)
        w, _ = atlas.mirror(w, keep, k, sides=sides)
    return col, np.clip(w, 0, 1)


def drawn_glow(alb, drawn, col, w, k):
    """alb with its glowing texels (glow_layer's) the drawing's own shapes in Raven's colours: a
    rune, too large to be put back as he drew it (redraw.keep_special), is toned among its own
    texels only; the dark stone around the mana's runes had pulled them down with it."""
    from scipy import ndimage
    lin = lambda a: (np.clip(np.asarray(a, np.float64) / 255, 0, 1)) ** 2.2      # noqa: E731
    gauss = lambda y: ndimage.gaussian_filter(y, GLOW_SCALE * k, mode='nearest')     # noqa: E731
    den = np.maximum(gauss(w), 1e-6)
    b, d = lin(col), lin(drawn)
    gain = np.dstack([gauss(b[..., c] * w) / den / np.maximum(gauss(d[..., c] * w) / den, 1e-4) for c in range(3)])
    out = np.clip(d * np.clip(gain, *GLOW_GAIN), 0, 1) ** (1 / 2.2) * 255
    return np.clip(np.round(alb * (1 - w[..., None]) + out * w[..., None]), 0, 255).astype(np.uint8)


def drawn_albedo(orig, drawn, k, mask, scale=None, up=None, full=False, glow=None, mats=None):
    """A skin's albedo (9.6, the owner's playtests): the drawing itself, its colour and brightness
    pulled to Raven's only as averaged over `scale` of his texels (TONE_SCALE; a smooth gain per
    channel within GLOW_GAIN: FLUX's new colours, the moss on the angel, go; its detail and form
    stay), its highlights through a soft knee to `up` (GLOSS_UP) over its surroundings (the first
    run's barrel and statues read wet and metallic). Taking Raven's colour texel by texel instead
    brought back his palette's dither and his blur. orig: the original (1x, the gutter filled),
    drawn: the drawing at k times with its light taken out, mask: its pieces (k), full: within
    GLOW_GAIN, not TONE_GAIN (a row's `tone=limited`), glow: glow_layer's weight: those texels
    are left out of the averages (the mana's runes tinted the stone around them), mats: (each of
    the original's texels' material, the materials' weights at k): the averages are taken within
    each material, his against the drawing's, and the gains mixed by the weights (a barrel's
    bands, a few texels wide, took the staves' correction and the staves the bands')."""
    from scipy import ndimage
    from PIL import Image
    scale = TONE_SCALE if scale is None else scale
    up = GLOSS_UP if up is None else up
    H, W = drawn.shape[:2]
    lin = lambda a: (np.clip(a.astype(np.float64) / 255, 0, 1)) ** 2.2      # noqa: E731
    gauss = lambda y, s: ndimage.gaussian_filter(y, s, mode='nearest')     # noqa: E731
    base = lin(np.asarray(Image.fromarray(orig).resize((W, H), Image.BICUBIC)))
    d = lin(drawn)
    w = mask if glow is None else mask * (1.0 - np.clip(2.0 * glow, 0, 1))
    gain = np.dstack([masked_smooth(base[..., c], w, scale * k, gauss) / np.maximum(masked_smooth(d[..., c], w, scale * k, gauss), 1e-4)
                      for c in range(3)])
    if mats is not None:
        idx, W_ = mats
        free = w.astype(np.float64)
        f1 = np.asarray(Image.fromarray(free.astype(np.float32)).resize(idx.shape[::-1], Image.BOX)).astype(np.float64)
        rav, total, share = lin(orig), np.zeros_like(gain), np.zeros((H, W))
        for i in range(len(W_)):
            here = (idx == i) * f1
            if here.sum() < 1:
                continue
            n1 = gauss(here, scale)
            wi = W_[i] * free
            n4 = gauss(wi, scale * k)
            up4 = lambda y: np.asarray(Image.fromarray(y.astype(np.float32)).resize((W, H), Image.BILINEAR)).astype(np.float64)   # noqa: E731
            # sure where both have some of the material nearby; else the plain gain
            sure = np.clip(np.minimum(up4(n1), n4) / 0.02, 0, 1)
            g = np.dstack([up4(gauss(rav[..., c] * here, scale) / np.maximum(n1, 1e-6)) /
                           np.maximum(gauss(d[..., c] * wi, scale * k) / np.maximum(n4, 1e-6), 1e-4) for c in range(3)])
            v = W_[i] * sure
            total += np.clip(g, *GLOW_GAIN) * v[..., None]
            share += v
        gain = total + gain * np.clip(1.0 - share, 0, 1)[..., None]
    out = d * np.clip(gain, *(GLOW_GAIN if full else TONE_GAIN))
    y = np.maximum(out @ LUM3, 1e-4)
    ld = np.log(y / np.maximum(masked_smooth(y, mask, GLOSS_SCALE * k, gauss), 1e-4))
    knee = np.log(up)
    soft = np.where(ld > 0, knee * np.tanh(ld / knee), ld)
    out = np.clip(out * np.exp(soft - ld)[..., None], 0, 1) ** (1 / 2.2)
    return np.clip(np.round(out * 255), 0, 255).astype(np.uint8)


def _decode_n(n):
    v = n.astype(np.float64) / 127.5 - 1.0
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


def _encode_n(v):
    v = v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)
    return np.clip(np.round((v + 1.0) * 127.5), 0, 255).astype(np.uint8)


def _seam_sides(atlas, seam, k, inset):
    """A seam's two sides at scale k: [(triangle, the edge's start, its direction, its length, the
    inward normal, the sample points, the across direction)], both sides sampled at the same
    places along the edge (as many as the longer side has texels), or None for a degenerate edge.
    The across direction (in the atlas) points from the first side's triangle into the second's on
    both: away from the edge on the second, towards it on the first."""
    ta, ea, ra, tb, eb, rb = seam
    geo = []
    for t, (p, q), r in ((ta, ea, ra), (tb, eb, rb)):
        P, Q, R = np.array(p) * k, np.array(q) * k, np.array(r) * k
        d = Q - P
        L = np.hypot(d[0], d[1])
        if L < 1e-6:
            return None
        nrm = np.array([-d[1], d[0]]) / L
        if np.dot(R - P, nrm) < 0:
            nrm = -nrm
        geo.append((t, P, d, L, nrm))
    N = max(4, int(np.ceil(max(geo[0][3], geo[1][3]))) + 1)
    lam = (np.arange(N) + 0.5) / N
    return [(t, P, d, L, nrm, P + lam[:, None] * d + nrm * inset, nrm if i else -nrm)
            for i, (t, P, d, L, nrm) in enumerate(geo)]


def _basis(side):
    """A side's normal-map axes along the edge and across it (tangent space: x the atlas's right,
    y its up): the same directions on the model on both sides of a seam, whichever way each piece
    is laid out (the edge's ends are in the model's order; across points from one side into the
    other), so their tilts compare without the model's geometry (the engine's smooth normals
    already agree at a welded seam, G15)."""
    _, _, d, L, _, _, across = side
    u = np.array([d[0] / L, -d[1] / L, 0.0])
    w = np.array([across[0], -across[1], 0.0])
    return np.stack([u, w, [0.0, 0.0, 1.0]])         # rows: tangent = c @ this, c = tangent @ this.T


def _read_side(src, side, normal):
    """A side's values at its sample points: colors, or a normal map's tilts along the edge, across
    it and up (comparable between the two sides)."""
    pts = side[5]
    c = bilinear(src, pts[:, 0], pts[:, 1])
    if not normal:
        return c
    c = c / np.maximum(np.linalg.norm(c, axis=-1, keepdims=True), 1e-9)
    return c @ _basis(side).T


def _step(a, b, normal):
    """The difference of two sides' samples: linear luminance, or degrees between tilts."""
    if normal:
        return np.degrees(np.arccos(np.clip((a * b).sum(-1), -1, 1)))
    la = (np.clip(a[:, :3] / 255, 0, 1) ** 2.2) @ LUM3
    lb = (np.clip(b[:, :3] / 255, 0, 1) ** 2.2) @ LUM3
    return np.abs(la - lb)


LUM3 = np.array([0.2126, 0.7152, 0.0722])
AGREE = 0.25        # the two sides' original colors this far apart (RGB distance, 0..1) or more: a boundary Raven painted;
                    # half as far or less: one surface going on (blended fully)


def agreement(sides, k, orig=None, mat=None):
    """Per sample of a seam how much the surface continues across it, 0 to 1: the two sides'
    original colors alike (1 up to half of AGREE apart, 0 at AGREE: Raven painted a boundary there,
    the steel of a pauldron against a green sleeve) and the same material (mat: per texel at 1x,
    holes filled). orig: the original at 1x with its gutter filled (the samples sit just inside a
    piece's edge). None: everywhere 1."""
    n = len(sides[0][5])
    w = np.ones(n)
    if orig is not None:
        ca, cb = (bilinear(orig[..., :3], s[5][:, 0] / k, s[5][:, 1] / k) for s in sides)
        w *= np.clip(2 - 2 * np.linalg.norm(ca - cb, axis=-1) / 255 / AGREE, 0, 1)
    if mat is not None:
        h, w1 = mat.shape
        ma, mb = (mat[np.clip((s[5][:, 1] / k).astype(int), 0, h - 1), np.clip((s[5][:, 0] / k).astype(int), 0, w1 - 1)] for s in sides)
        w *= ma == mb
    return w


def blend_seams(img, atlas, k, band=2.0, normal=False, inset=0.75, orig=None, mat=None):
    """Each seam's two sides pulled to their average at the edge where the surface continues across
    it (agreement: Raven's colors and the material alike on both sides), fading over `band` texels
    (1x) into each triangle; img at k times the atlas, 8-bit or float. The sides are read `inset`
    texels (of img) inside their edge, off the gutter, at the same places along it. normal: img is
    a normal map, its tilts compared along and across the edge (a seam often joins pieces laid
    out in opposite directions, whose colors mean different directions). Returns the new image
    and the seams' mean step before and after (seam_steps)."""
    H, W = img.shape[:2]
    flt = img.dtype.kind == 'f'
    src = _decode_n(img) if normal else img.astype(np.float64)
    acc = np.zeros(src.shape)
    wsum = np.zeros((H, W))
    for seam in atlas.seams():
        sides = _seam_sides(atlas, seam, k, inset)
        if sides is None:
            continue
        agree = agreement(sides, k, orig, mat)
        if not agree.any():
            continue
        a, b = [_read_side(src, s, normal) for s in sides]
        avg = a + b
        avg = avg / np.maximum(np.linalg.norm(avg, axis=-1, keepdims=True), 1e-9) if normal else avg / 2
        for side, col in zip(sides, (a, b)):
            t, P, d, L, nrm = side[:5]
            delta = (avg - col) @ _basis(side) if normal else avg - col      # back to tangent space
            delta = delta * agree[:, None]
            ys, xs = atlas.texels(t, k, H, W)
            rel = np.stack([xs + 0.5, ys + 0.5], 1) - P
            lt = np.clip(rel @ d / (L * L), 0, 1)
            wgt = np.clip(1 - (rel @ nrm) / (band * k), 0, 1)
            sel = wgt > 0
            if not sel.any():
                continue
            # the delta at the texel's place along the edge, linear between the samples
            n = len(delta)
            f = np.clip(lt[sel] * n - 0.5, 0, n - 1)
            i0 = np.floor(f).astype(int)
            i1 = np.minimum(i0 + 1, n - 1)
            fr = (f - i0)[:, None]
            acc[ys[sel], xs[sel]] += wgt[sel][:, None] * (delta[i0] * (1 - fr) + delta[i1] * fr)
            wsum[ys[sel], xs[sel]] += wgt[sel]
    # where two seams' bands meet (a corner) their deltas are averaged, not added
    out = src + acc / np.maximum(wsum, 1.0)[..., None]
    res = _encode_n(out) if normal else out if flt else np.clip(np.round(out), 0, 255).astype(np.uint8)
    return (res, seam_steps(img, atlas, k, normal, inset, orig, mat),
            seam_steps(res, atlas, k, normal, inset, orig, mat))


def seam_steps(img, atlas, k, normal=False, inset=0.75, orig=None, mat=None):
    """The seams' mean step where the surface continues across them (agreement 1, blended fully;
    everywhere without orig and mat): the two sides read just inside their edges at the same
    places, the difference of their linear luminance (a float image: of its values; a normal map:
    the angle between their tilts, degrees)."""
    src = _decode_n(img) if normal else img.astype(np.float64)
    if not normal and img.dtype.kind == 'f' and src.ndim == 3 and src.shape[-1] == 3:
        src = src * 255.0           # a float color image (0..1): as 8-bit
    steps = []
    for seam in atlas.seams():
        sides = _seam_sides(atlas, seam, k, inset)
        if sides is None:
            continue
        keep = agreement(sides, k, orig, mat) >= 1.0
        if keep.any():
            a, b = [_read_side(src, s, normal) for s in sides]
            steps.append(_step(a[keep], b[keep], normal))
    return float(np.concatenate(steps).mean()) if steps else 0.0


def inner_step(img, mask):
    """The mean step between neighbouring texels inside the islands (linear luminance): what a
    seam's step is measured against."""
    y = (np.clip(img[..., :3].astype(np.float64) / 255, 0, 1) ** 2.2) @ (0.2126, 0.7152, 0.0722)
    dx = np.abs(np.diff(y, axis=1))[mask[:, 1:] & mask[:, :-1]]
    dy = np.abs(np.diff(y, axis=0))[mask[1:] & mask[:-1]]
    return float(np.concatenate([dx, dy]).mean()) if len(dx) + len(dy) else 0.0


def _island_colors(n):
    """n distinct colors (golden-angle hues, two lightnesses)."""
    import colorsys
    return np.array([[round(255 * c) for c in colorsys.hsv_to_rgb((i * 0.618034) % 1, 0.75, 1.0 if i % 2 else 0.7)]
                     for i in range(n)], np.uint8)


MATERIAL_COLORS = {'stone': (150, 150, 150), 'marble': (220, 220, 230), 'brick': (170, 90, 70), 'tile': (200, 120, 90),
                   'plaster': (230, 220, 190), 'wood': (140, 90, 40), 'iron': (90, 100, 120), 'blackiron': (60, 60, 70), 'steel': (150, 180, 220),
                   'bronze': (200, 130, 60), 'gold': (240, 200, 40), 'silver': (230, 235, 245), 'rust': (170, 70, 30),
                   'cloth': (60, 160, 70), 'leather': (120, 70, 50), 'hide': (110, 150, 60), 'flesh': (240, 160, 150),
                   'bone': (240, 235, 200), 'hair': (90, 60, 140), 'earth': (110, 90, 60), 'foliage': (40, 120, 40),
                   'ice': (150, 220, 250), 'glass': (180, 240, 240), 'crystal': (200, 80, 240), 'parchment': (230, 210, 160),
                   'wax': (250, 240, 210)}


def pieces_card(m, atlas, skin, out, views=(0, 90, 180, 270), size=360, scale=None, mats=None):
    """A card for naming the atlas's pieces (9.6): the skin with each island outlined and numbered,
    the material each texel gets (mats: (per texel an index, the names), materials.texel_materials';
    without it the islands in false colors), and the model from four sides, as drawn and colored and
    numbered by island (where a piece sits on the model). skin: the skin's RGB at 1x."""
    import mdlview
    from PIL import Image, ImageDraw
    n = len(atlas.islands)
    cols = _island_colors(n)
    k = scale or max(1, min(4, 1800 // (2 * max(atlas.sw, 1) + 12)))
    ids = atlas.ids(k, 0.0)
    fc = np.where((ids >= 0)[..., None], cols[np.maximum(ids, 0)], 0).astype(np.uint8)
    big = np.asarray(Image.fromarray(skin).resize((atlas.sw * k, atlas.sh * k), Image.NEAREST))
    # the id of each texel, exactly, for the views: R, G the island + 1, B 255 on the model
    code = np.zeros((atlas.sh * k, atlas.sw * k, 3), np.uint8)
    code[..., 0] = (ids + 1) & 255
    code[..., 1] = (ids + 1) >> 8
    code[..., 2] = np.where(ids >= 0, 255, 0)
    renders = []
    for yaw in views:
        r = mdlview.render(m, code, 0, yaw, 10.0, size, bg=(0, 0, 0), nearest=True)
        rid = (r[..., 0].astype(int) | (r[..., 1].astype(int) << 8)) - 1
        rid[r[..., 2] < 128] = -1
        img = np.where((rid >= 0)[..., None], cols[np.maximum(rid, 0)], 30).astype(np.uint8)
        tex = mdlview.render(m, skin, 0, yaw, 10.0, size, bg=(30, 30, 30), nearest=True)
        renders.append((yaw, img, rid, tex))
    pw = atlas.sw * k + 12
    W = max(pw * 2, len(views) * (size + 4))
    H = atlas.sh * k + 2 * (size + 20) + 24 + (16 if mats is not None else 0)
    card = Image.new('RGB', (W, H), (20, 20, 20))
    card.paste(Image.fromarray(big), (0, 20))
    if mats is None:
        card.paste(Image.fromarray(fc), (pw, 20))
    d = ImageDraw.Draw(card)
    d.text((4, 4), f"{m.get('name', '')}  {atlas.sw}x{atlas.sh}, {len(atlas.uv)} triangles, {n} islands, "
                   f"{len(atlas.seams())} seam edges, {len(atlas.mirrors())} mirror pieces", fill=(255, 255, 0))
    if mats is not None:
        idx, names = mats
        big_idx = np.kron(idx, np.ones((k, k), int))
        mc = np.array([MATERIAL_COLORS.get(nm, (255, 0, 255)) for nm in names], np.uint8)
        mimg = np.where(((big_idx >= 0) & (ids >= 0))[..., None], mc[np.maximum(big_idx, 0)], 0).astype(np.uint8)
        card.paste(Image.fromarray(mimg), (pw, 20))
        x = 4
        for i, nm in enumerate(names):
            if (idx == i).any():
                d.rectangle([x, atlas.sh * k + 24, x + 10, atlas.sh * k + 34], fill=tuple(int(v) for v in mc[i]))
                d.text((x + 14, atlas.sh * k + 23), nm, fill=(230, 230, 230))
                x += 20 + 7 * len(nm)
    for i, ts in enumerate(atlas.islands):
        c = atlas.uv[ts].reshape(-1, 2).mean(0) * k
        for ox in range(2):
            d.text((ox * pw + c[0] - 6, 20 + c[1] - 6), str(i), fill=(255, 255, 255), stroke_width=2, stroke_fill=(0, 0, 0))
    for t in range(len(atlas.uv)):
        P = atlas.uv[t] * k
        d.line([(p[0], 20 + p[1]) for p in P] + [(P[0][0], 20 + P[0][1])], fill=(90, 90, 90))
    y0 = atlas.sh * k + 24 + (16 if mats is not None else 0)
    for j, (yaw, img, rid, tex) in enumerate(renders):
        x0 = j * (size + 4)
        card.paste(Image.fromarray(tex), (x0, y0 + 16))
        card.paste(Image.fromarray(img), (x0, y0 + size + 36))
        d.text((x0 + 4, y0), f'yaw {yaw}', fill=(255, 255, 0))
        for i in np.unique(rid[rid >= 0]):
            ys, xs = np.nonzero(rid == i)
            if len(ys) < 20:
                continue
            d.text((x0 + xs.mean() - 6, y0 + size + 36 + ys.mean() - 6), str(i), fill=(255, 255, 255),
                   stroke_width=2, stroke_fill=(0, 0, 0))
    card.save(out)
    return card


def lost_paint(orig, out, inside, k):
    """The share of the pieces' texels (inside, 1x) whose paint is gone: under a quarter of the
    original's luminance over about 5 texels, where the original isn't near-black itself. The model
    took an atlas for a picture and drew the object on black over the pieces (a catapult across the
    catapult's sheet): the layout alone was a note, and such skins passed."""
    from imaging import _box, _lin, _smooth
    a = _lin(orig[..., :3]) @ LUM3
    b = _box(_lin(out[..., :3]) @ LUM3, k)[:a.shape[0], :a.shape[1]]
    f = inside.astype(np.float64)
    w = np.maximum(_smooth(f, 2, False), 1e-6)
    a, b = _smooth(a * f, 2, False) / w, _smooth(b * f, 2, False) / w
    return float((inside & (a > 0.004) & (b < 0.25 * a)).sum() / max(inside.sum(), 1))


def black_over(orig, out, inside, k):
    """The pieces' texels (1x, bool) black in out where the original has paint, averaged over about
    3 texels: a face the model took for the background. Few of them are lost to lost_paint's share
    (four bronze faces of the acid orb in the hand, 2.5 %, a hole in the model)."""
    from imaging import _box, _lin, _smooth
    a = _lin(orig[..., :3]) @ LUM3
    b = _box(_lin(out[..., :3]) @ LUM3, k)[:a.shape[0], :a.shape[1]]
    f = inside.astype(np.float64)
    w = np.maximum(_smooth(f, 1, False), 1e-6)
    a, b = _smooth(a * f, 1, False) / w, _smooth(b * f, 1, False) / w
    return inside & (a > 0.01) & (b < 0.003) & (b < 0.2 * a)


def put_back(orig, drawn, inside, k, seen=None):
    """drawn (k times) with the original's own paint, upscaled, where the model left black over it
    (black_over, a texel wider, a soft edge). seen: the image that says where, the drawing in
    Raven's tone: the model's dark shading, which the tone lifts, is no lost face (patches of blur
    on the crusader's studs). Returns it and how many texels were."""
    from PIL import Image
    from scipy import ndimage
    gone = black_over(orig, drawn if seen is None else seen, inside, k)
    n = int(gone.sum())
    if not n:
        return drawn, 0
    H, W = drawn.shape[:2]
    m = ndimage.binary_dilation(gone, iterations=1).astype(np.uint8) * 255
    w = np.asarray(Image.fromarray(m).resize((W, H), Image.BILINEAR)).astype(np.float64)[..., None] / 255
    big = np.asarray(Image.fromarray(orig).resize((W, H), Image.LANCZOS)).astype(np.float64)
    return np.clip(np.round(drawn * (1 - w) + big * w), 0, 255).astype(np.uint8), n


def piece_layout(orig, out, ids, k, min_texels=64):
    """Per island the shapes the drawing kept: the correlation of its luminance detail with the
    original's inside the island (the drawing scaled down to the original's size), for islands of
    at least min_texels texels whose original has detail. {island: correlation}. A piece the model
    drew something else into (a face in the archer's hood crown, horns on a neck plate) falls."""
    from imaging import _box, _corr, _highpass, _lin
    from pipeline import LUM
    a = _lin(orig[..., :3]) @ LUM
    b = _box(_lin(out[..., :3]) @ LUM, k)
    h, w = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    a, b, ids = a[:h, :w], b[:h, :w], ids[:h, :w]
    r = max(2, min(h, w) // 16)
    ha, hb = _highpass(a, r), _highpass(b, r)
    res = {}
    for i in np.unique(ids[ids >= 0]):
        sel = ndimage.binary_erosion(ids == i)     # its inside: a strip one or two texels wide reads noise (the bow's 0.1 in every drawing)
        if sel.sum() < min_texels or ha[sel].std() < 0.02 * max(float(a[sel].mean()), 1e-6):
            continue
        res[int(i)] = _corr(ha, hb, sel)
    return res


class Models:
    """The alias models behind an export's skins, read from the game's paks once each (mdlview.py):
    a skin's Atlas, None where its model can't be read (a name the paks don't have)."""

    def __init__(self, data_dir):
        import mdlview
        self.mv = mdlview
        self.files = mdlview.model_files(data_dir)
        self.cache = {}

    def atlas(self, e):
        """e: the export's entry of a skin (models/imp.mdl_0, its size and paks)."""
        name = e.stem.rsplit('_', 1)[0]
        game = e.paks[0].split('/')[0] if getattr(e, 'paks', None) else None
        key = (name, e.w, e.h, game)
        if key not in self.cache:
            try:
                self.cache[key] = Atlas(self.mv.load(self.files, name, (e.w, e.h), game, max_frames=8))
            except (KeyError, ValueError):
                self.cache[key] = None
        return self.cache[key]
