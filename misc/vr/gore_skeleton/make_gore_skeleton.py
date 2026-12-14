# make_gore_skeleton.py <lowpolyskeleton_rigged.mb> <body.mds> <out.pk3>
#
# The bones inside the voxel gore's bodies (cg_gore.cpp, "the skeleton"): "Lowpoly Skeleton" by
# 606tom (renderhub.com/606tom/lowpoly-skeleton, Extended Use License) read straight from its
# Maya binary file, fitted to a player model's rest pose (frame 0 of its body.mds, B.J.'s
# bj2/body.mds was used) and written as models/vr_gore/skeleton.obj in a pk3.
#
# The .mb's bones are one mesh each. Their own vertices are the model as it was made (standing,
# arms down, knees a little bent); the rig's transforms only move some of them about, so they
# are left out. The right arm's bones had been moved off by the rig: they are the left arm's,
# mirrored. The throat's cartilages (not bone) and two leftover shapes are left out.
#
# Each bone goes in a group between two joints of RTCW's player skeleton (the femur from the
# hip to the knee, the ribs and spine from the pelvis to the neck...). The group is turned and
# scaled from the joints worked out on the low poly skeleton to the player's, and the game does
# the same again from the player's to each model's own (#j and #seg lines, see the file's head).
# The skull and jaw go into head models, fitted to each head's shape by the game.
#
# Needs numpy.
import math, struct, sys, zipfile
import numpy as np

# --------------------------------------------------------------------------- Maya binary (.mb)

def read_mb(path):
    """The file's nodes: name -> [type, parent, {attribute: [(chunk type, data)]}]."""
    d = open(path, 'rb').read()
    chunks = []

    def walk(off, end, depth):
        start = off
        while off + 16 <= end:
            tag = d[off:off + 4]
            size = struct.unpack('>Q', d[off + 8:off + 16])[0]
            body = off + 16
            if tag in (b'FOR8', b'LIS8', b'CAT8', b'PRO8'):
                chunks.append((depth, 'FOR8', d[body:body + 4].decode('latin1'), size, body + 4))
                walk(body + 4, body + size, depth + 1)
                off = body + size
            else:
                chunks.append((depth, tag.decode('latin1'), '', size, body))
                off = start + ((body + size - start + 7) & ~7)     # aligned from the group's start

    walk(0, len(d), 0)
    nodes = {}
    i = 0
    while i < len(chunks):
        c = chunks[i]
        if c[1] == 'FOR8' and c[2] in ('DMSH', 'XFRM', 'JOIN'):
            kids = []
            j = i + 1
            while j < len(chunks) and chunks[j][0] > c[0]:
                kids.append(chunks[j])
                j += 1
            crea = [k for k in kids if k[1] == 'CREA'][0]
            names = [x.decode('latin1') for x in d[crea[4] + 1:crea[4] + crea[3]].split(b'\0') if x]
            attrs = {}
            for k in kids:
                if k[1] == 'CREA':
                    continue
                b = d[k[4]:k[4] + k[3]]
                if k[1] == 'MESH':
                    attrs['__MESH'] = b
                    continue
                key = b.split(b'\0')[0].decode('latin1')
                attrs.setdefault(key, []).append((k[1], b[len(key) + 2:]))
            nodes[names[0]] = [c[2], names[1] if len(names) > 1 else None, attrs]
            i = j
        else:
            i += 1
    return nodes


def mesh_of(attrs):
    """A mesh node's own vertices (with its tweaks) and polygons."""
    b = attrs['__MESH']
    p = b.index(b'\0') + 2
    nf = struct.unpack('>I', b[p:p + 4])[0]
    p += 4
    V = np.array(struct.unpack('>%df' % nf, b[p:p + nf * 4]), dtype=float).reshape(-1, 3)
    p += nf * 4
    ne = struct.unpack('>I', b[p:p + 4])[0]
    p += 4
    E = np.array(struct.unpack('>%dI' % ne, b[p:p + ne * 4]), dtype=np.int64).reshape(-1, 2) & 0x0fffffff
    p += ne * 4
    nfe = struct.unpack('>I', b[p:p + 4])[0]
    p += 4
    polys, cur = [], []
    for x in struct.unpack('>%dI' % nfe, b[p:p + nfe * 4]):
        e = E[x & 0x0fffffff]
        cur.append(int(e[1]) if x & 0x80000000 else int(e[0]))     # (reversed: from its end)
        if x & 0x60000000 == 0x60000000:                            # the face's last edge
            polys.append(cur)
            cur = []
    for k, v in attrs.items():
        if k.startswith('pt[') and v[0][0] == 'FLT3':
            a, z = (int(n) for n in k[3:-1].split(':'))
            t = np.array(struct.unpack('>%df' % (3 * (z - a + 1)), v[0][1][:12 * (z - a + 1)])).reshape(-1, 3)
            n = min(len(V) - a, len(t))
            V[a:a + n] += t[:n]
    return V, polys


ARM = ('Humerus', 'Phalanx', 'Metacarpal', 'Pisiform', 'Triquetrum', 'Hamate', 'Trapez', 'Capitate',
       'Scaphoid', 'Lunate', 'Radius', 'Ulna')


def bones_of(nodes):
    """The bones: name -> (vertices in RTCW's axes, polygons)."""
    raw = {}
    for n, (t, parent, A) in nodes.items():
        if t != 'DMSH' or '__MESH' not in A:
            continue
        if any(k in n for k in ('polySurface', 'Thyroid', 'Cricoid', 'Hyoid')):
            continue
        raw[n] = mesh_of(A)
    out = {}
    for n, (V, P) in raw.items():
        if '_Right' in n and 'Foot' not in n and any(k in n for k in ARM):
            V, P = raw[n.replace('_Right', '_Left')]
            V = V * np.array([-1, 1, 1])
            P = [f[::-1] for f in P]
        name = n.replace('ShapeOrig', '').replace('Shape', '')
        out[name] = (V[:, [2, 0, 1]].copy(), P)        # Maya Y up, facing Z -> RTCW X forward, Y left, Z up
    return out

# --------------------------------------------------------------------------- RTCW .mds

def mds_rest(path):
    """Frame 0's joints: name -> position (the pose RE_GetSkeleton gives the gore)."""
    d = open(path, 'rb').read()
    numFrames, numBones, ofsFrames, ofsBones = struct.unpack('<4i', d[80:96])
    names, pos = [], []
    fo = ofsFrames
    parentOffset = struct.unpack('<3f', d[fo + 40:fo + 52])
    for i in range(numBones):
        o = ofsBones + i * 80
        names.append(d[o:o + 64].split(b'\0')[0].decode())
        parent, tw, pdist, flags = struct.unpack('<iffi', d[o + 64:o + 80])
        oa = struct.unpack('<2h', d[fo + 52 + i * 12 + 8:fo + 52 + i * 12 + 12])
        if parent < 0:
            pos.append(np.array(parentOffset))
        else:
            p, y = (math.radians(a * 360.0 / 65536) for a in oa)
            pos.append(pos[parent] + pdist * np.array([math.cos(p) * math.cos(y), math.cos(p) * math.sin(y), -math.sin(p)]))
    return dict(zip(names, pos))

# --------------------------------------------------------------------------- fitting

def ends(V, frac=0.06):
    c = V.mean(0)
    ax = np.linalg.svd(V - c)[2][0]
    t = (V - c) @ ax
    L = t.max() - t.min()
    lo, hi = V[t <= t.min() + frac * L].mean(0), V[t >= t.max() - frac * L].mean(0)
    return (hi, lo) if hi[2] > lo[2] else (lo, hi)      # top, bottom


def rot_between(a, b):
    a, b = a / np.linalg.norm(a), b / np.linalg.norm(b)
    v, c = np.cross(a, b), a @ b
    if np.linalg.norm(v) < 1e-9:
        return np.eye(3)
    K = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + K + K @ K / (1 + c)


def main(mb, mds, out):
    B = bones_of(read_mb(mb))
    J = mds_rest(mds)
    side = lambda n: 'L' if B[n][0].mean(0)[1] > 0 else 'R'
    find = lambda pre, s: [n for n in B if n.startswith(pre) and side(n) == s][0]
    # where RTCW's joints are on the low poly skeleton
    S = {}
    for s in 'LR':
        V = B[find('Femur', s)][0]
        z = V[:, 2]
        top = V[z >= z.max() - 0.14 * (z.max() - z.min())]
        hip = top[np.abs(top[:, 1]) <= np.median(np.abs(top[:, 1]))].mean(0)     # the head, not the trochanter
        fbot = ends(V)[1]
        ttop = ends(B[find('Tibia', s)][0])[0]
        mt = B[find('Metatarsal2', s)][0]
        S[f'Bip01 {s} Thigh'] = hip
        S[f'Bip01 {s} Calf'] = (fbot + ttop) / 2
        S[f'Bip01 {s} Foot'] = B[find('Talus', s)][0].mean(0)
        S[f'Bip01 {s} Toe0'] = mt[mt[:, 0] >= mt[:, 0].max() - 0.15 * np.ptp(mt[:, 0])].mean(0)
        S[f'Bip01 {s} UpperArm'], S[f'Bip01 {s} Forearm'] = ends(B[find('Humerus', s)][0])
        S[f'Bip01 {s} Hand'] = (B[find('Lunate', s)][0].mean(0) + B[find('Scaphoid', s)][0].mean(0)) / 2
        dp = B[find('DistalPhalanx3', s)][0]
        S[f'Bip01 {s} Finger22'] = dp[dp[:, 2] >= dp[:, 2].max() - 0.2 * np.ptp(dp[:, 2])].mean(0)
    S['Bip01 Pelvis'] = (S['Bip01 L Thigh'] + S['Bip01 R Thigh']) / 2
    S['Bip01 Pelvis'][1] = 0
    S['Bip01 Neck'] = (B['ThoracicVertebra1'][0].mean(0) + B['CervicalVertebra7'][0].mean(0)) / 2
    S['Bip01 Head'] = B['Atlas'][0].mean(0)
    # a stray bone or two the rig left far off
    c0 = np.median(np.vstack([v for v, p in B.values()]), 0)
    for n in [n for n in B if abs(B[n][0].mean(0)[0] - c0[0]) > 6]:
        print('left out (out of place):', n)
        del B[n]

    TORSO = ('HipBone', 'Sacrum', 'Lumbar', 'Thoracic', 'Rib', 'FalseRib', 'FloatingRib', 'Sternum', 'Clavicle', 'Scapula')
    FOOT = ('Foot', 'Metatarsal', 'Calcaneus', 'Talus', 'Cuboid', 'Navicular', 'MedialCun', 'IntermediateCun', 'LateralCun')

    def group(n):
        s = side(n)
        if n.startswith(TORSO):
            return 'Bip01 Pelvis', 'Bip01 Neck', 'fill'
        if n.startswith(('Cervical', 'Axis', 'Atlas')):
            return 'Bip01 Neck', 'Bip01 Head', 'fill'
        if n.startswith('Cranium'):
            return 'head', 'head', 'shell'      # (the brains stay inside)
        if n.startswith('Mandible'):
            return 'head', 'head', 'fill'
        if n.startswith(('Femur', 'Patella')):
            return f'Bip01 {s} Thigh', f'Bip01 {s} Calf', 'fill'
        if n.startswith(('Tibia', 'Fibula')):
            return f'Bip01 {s} Calf', f'Bip01 {s} Foot', 'fill'
        if n.startswith('Humerus'):
            return f'Bip01 {s} UpperArm', f'Bip01 {s} Forearm', 'fill'
        if n.startswith(('Radius', 'Ulna')):
            return f'Bip01 {s} Forearm', f'Bip01 {s} Hand', 'fill'
        if n.startswith(FOOT):
            return f'Bip01 {s} Foot', f'Bip01 {s} Toe0', 'fill'
        return f'Bip01 {s} Hand', f'Bip01 {s} Finger22', 'fill'

    # the head's bones stay in the low poly skeleton's own proportions, round RTCW's head joint
    hs = np.linalg.norm(J['Bip01 Head'] - J['Bip01 Neck']) / np.linalg.norm(S['Bip01 Head'] - S['Bip01 Neck'])
    pieces = []
    for n, (V, P) in B.items():
        a, b, mode = group(n)
        if a == 'head':
            W = J['Bip01 Head'] + hs * (V - S['Bip01 Head'])
        else:
            R = rot_between(S[b] - S[a], J[b] - J[a])
            W = J[a] + np.linalg.norm(J[b] - J[a]) / np.linalg.norm(S[b] - S[a]) * ((V - S[a]) @ R.T)
        pieces.append((a, n, b, mode, W, P))

    lines = ['# Brutally RealRTCW VR - the voxel gore\'s skeleton (models/vr_gore/skeleton.obj)',
             '# Bones from "Lowpoly Skeleton" by 606tom (renderhub.com/606tom/lowpoly-skeleton, Extended',
             '# Use License), made by misc/vr/gore_skeleton/make_gore_skeleton.py.',
             '# Inches in RTCW model space (X forward, Y left, Z up), fitted to the player skeleton\'s',
             '# rest pose. The game fits each group to a model\'s own joints:',
             '#   #j <joint>|x y z                 where that joint is here',
             '#   #seg <from>|<to>|<fill or shell> the next object\'s joints ("head": into the head model)',
             '']
    for k in sorted(S):
        lines.append('#j %s|%.3f %.3f %.3f' % ((k,) + tuple(J[k])))
    base, tris = 1, 0
    for a, n, b, mode, W, P in sorted(pieces, key=lambda p: (p[0], p[1])):
        lines += ['', '#seg %s|%s|%s' % (a, b, mode), 'o ' + n]
        lines += ['v %.3f %.3f %.3f' % tuple(v) for v in W]
        for f in P:
            for i in range(1, len(f) - 1):
                lines.append('f %d %d %d' % (base + f[0], base + f[i], base + f[i + 1]))
                tris += 1
        base += len(W)
    text = '\n'.join(lines) + '\n'
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('models/vr_gore/skeleton.obj', text)
    print('%d bones, %d vertices, %d triangles -> %s' % (len(pieces), base - 1, tris, out))


if __name__ == '__main__':
    main(*sys.argv[1:4])
