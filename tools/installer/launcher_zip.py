# tools/installer/launcher_zip.py <zip> <program folder> <recomplauncher.json>: RecompLauncher's download, a portable
# zip (the launcher runs no installers): recomplauncher.json at the top, the program's folder - what the installer
# installs, builder\prepare.exe included - as game/. The launcher unpacks it in its install folder and runs
# "game/smrpg-recomp.exe --prepare" as its setup step (recomplauncher.json). From the Makefile (`make installer`).
import os
import sys
import zipfile

out, folder, manifest = sys.argv[1:4]
files = []
for top, dirs, names in os.walk(folder):
    dirs.sort()
    for n in sorted(names):
        p = os.path.join(top, n)
        files.append((p, 'game/' + os.path.relpath(p, folder).replace(os.sep, '/')))
if not any(a == 'game/smrpg-recomp.exe' for _, a in files) or not any(a == 'game/builder/prepare.exe' for _, a in files):
    sys.exit('launcher_zip: smrpg-recomp.exe or builder/prepare.exe is missing from ' + folder)
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    z.write(manifest, 'recomplauncher.json')
    for p, a in files:
        z.write(p, a)
print('%s: recomplauncher.json and %d files in game/' % (out, len(files)))
