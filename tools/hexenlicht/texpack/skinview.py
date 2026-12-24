"""texpack's skin turntable (story 9.6): skinview.html with its data, a model's skins as Raven
painted them beside a pack's redraw, lit by a light that circles the model, the model animated.

  texpack.py turntable --select <skins> --pack <pack> --out <folder outside any git working tree>

The folder gets index.html (skinview.html), data/ (per model its poses, triangles and texture
coordinates as mdlview.py reads them, the poses' sequences by name), orig/ (the export's skins) and
pack/, a link to the pack's textures\\ (a directory junction). All of it is Raven's data: it stays
on this machine, never in the repository or a release (PLAN section 4). Serve it on localhost
(WebGL can't read images from file://):

  python -m http.server 8790 --bind 127.0.0.1 --directory <folder>
"""
import base64
import collections
import json
import os
import re
import shutil
import subprocess

import numpy as np

import mdlview
import skins

HERE = os.path.dirname(os.path.abspath(__file__))


def _b64(a):
    return base64.b64encode(np.ascontiguousarray(a).tobytes()).decode('ascii')


def outside_git(path):
    """Whether a folder is outside every git working tree (git says so; no git refuses)."""
    try:
        r = subprocess.run(['git', '-C', path, 'rev-parse', '--is-inside-work-tree'], capture_output=True, text=True)
    except OSError:
        return False
    return r.stdout.strip() == 'false' or 'not a git repository' in r.stderr


def sequences(names):
    """The poses' sequences: consecutive poses whose names share their letters (stand1 .. stand12)."""
    out = []
    for i, n in enumerate(names):
        base = re.sub(r'\d+$', '', n) or n
        if out and out[-1]['name'] == base and out[-1]['start'] + out[-1]['count'] == i:
            out[-1]['count'] += 1
        else:
            out.append({'name': base, 'start': i, 'count': 1})
    return out


def model_data(m):
    """A model's turntable data: poses (model units), the welded vertex of each (one place in every
    pose: a seam's duplicates, as r_smoothseams welds them), triangles and their texture
    coordinates as the engine's ((s + 0.5) / width, a back face's onseam vertex half a skin on)."""
    F = np.stack(m['frames']).astype(np.float32)                 # poses x verts x 3
    key = {}
    rep = np.zeros(F.shape[1], np.uint16)
    for v in range(F.shape[1]):
        rep[v] = key.setdefault(F[:, v].tobytes(), v)
    tris = np.array([vi for _, vi, _ in m['tris']], np.uint16).reshape(-1, 3)
    uv = np.array([skins.tri_uv(m, t) / (m['sw'], m['sh']) for t in range(len(m['tris']))], np.float32).reshape(-1, 6)
    return {'verts': int(F.shape[1]), 'pos': _b64(F), 'rep': _b64(rep), 'tris': _b64(tris), 'uv': _b64(uv),
            'seqs': sequences(m['names'])}


def write(ex, sel, pack, out, data_dir, log=print):
    """The turntable folder for the selected skins (export entries) and a pack."""
    out = os.path.abspath(out)
    os.makedirs(out, exist_ok=True)
    if not outside_git(out):
        raise SystemExit(f"turntable: {out} is in a git working tree (or git can't say): the folder holds Raven's data, write it elsewhere")
    files = mdlview.model_files(data_dir)
    by = collections.OrderedDict()
    for e in sorted(sel, key=lambda e: e.stem):
        by.setdefault((e.stem.rsplit('_', 1)[0], e.w, e.h, e.paks[0].split('/')[0] if e.paks else None), []).append(e)
    os.makedirs(os.path.join(out, 'data'), exist_ok=True)
    os.makedirs(os.path.join(out, 'orig'), exist_ok=True)
    tex = os.path.join(os.path.abspath(pack), 'textures')
    link = os.path.join(out, 'pack')
    if os.path.lexists(link):       # of an earlier pack: the link itself goes, never what it points to
        if not os.path.isjunction(link):
            raise SystemExit(f"turntable: {link} is not the link an earlier run made: move it away")
        os.rmdir(link)
    import _winapi
    _winapi.CreateJunction(tex, link)
    index = []
    for (name, w, h, game), es in by.items():
        try:
            m = mdlview.load(files, name, (w, h), game, max_frames=1 << 20)
        except (KeyError, ValueError) as err:
            log(f"turntable: {name}: {err}")
            continue
        fn = name.replace('models/', '').replace('/', '_') + f'_{w}x{h}' + (f'_{game}' if game else '') + '.json'
        with open(os.path.join(out, 'data', fn), 'w', encoding='utf-8') as f:
            json.dump(model_data(m), f)
        sk = []
        for e in es:
            o = os.path.join('orig', e.stem.replace('/', '_') + '.png')
            shutil.copyfile(os.path.join(ex, e.file), os.path.join(out, o))
            base = os.path.join(tex, e.stem)
            has = [s for s in ('_n', '_orm', '_e') if os.path.exists(base + s + '.png')]
            mat = open(base + '.mat', encoding='utf-8').read() if os.path.exists(base + '.mat') else ''
            sk.append({'stem': e.stem, 'orig': o.replace('\\', '/'), 'pack': ('pack/' + e.stem) if os.path.exists(base + '.png') else None,
                       'has': has, 'mat': mat})
        index.append({'name': name, 'file': 'data/' + fn, 'skins': sk})
    with open(os.path.join(out, 'data', 'index.json'), 'w', encoding='utf-8') as f:
        json.dump(index, f)
    shutil.copyfile(os.path.join(HERE, 'skinview.html'), os.path.join(out, 'index.html'))
    log(f"turntable: {len(index)} models, {sum(len(i['skins']) for i in index)} skins -> {out}\n"
        f"  serve it: python -m http.server 8790 --bind 127.0.0.1 --directory {out}")
    return len(index)
