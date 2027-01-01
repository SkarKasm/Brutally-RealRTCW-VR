# make_organs_pk3.py [out.pk3]
#
# The organs inside the voxel gore's bodies (cg_gore.cpp Gore_SetOrgans): lungs, heart, liver,
# stomach, intestines, kidneys, spleen and brain, fitted to the gore skeleton. organs.obj was made
# for the MoHAA port of this gore (Brutal Assault, organs-tool make_organs.py) from the Human
# Reference Atlas (HuBMAP) and BodyParts3D, both CC BY 4.0: ORGANS-SOURCES.txt has the credits and
# must ship with it. Written as models/vr_gore/organs.obj (and the credits) in z_vr_organs.pk3;
# the game reads it after models/vr_gore/skeleton.obj (z_vr_skeleton.pk3), which it needs.
import os, sys, zipfile

here = os.path.dirname(os.path.abspath(__file__))
out = sys.argv[1] if len(sys.argv) > 1 else 'z_vr_organs.pk3'
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
    z.write(os.path.join(here, 'organs.obj'), 'models/vr_gore/organs.obj')
    z.write(os.path.join(here, 'ORGANS-SOURCES.txt'), 'models/vr_gore/ORGANS-SOURCES.txt')
print(out)
