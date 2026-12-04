"""tools/linux/launcher_json.py <out>: the Linux build's recomplauncher.json (RecompLauncher), made from the one at the
top of the repository (the Windows zip's), so both say the same about the game, its input and its settings.

What changes on Linux (RecompLauncher's guide: AppImages, Where your game writes):
- the program: the AppImage, which the launcher unpacks and starts through its AppRun; AppRun itself for the tarball
  (the first one that exists runs); the Windows build's program last, which no Linux install has. Both files name a
  program for every system: RecompLauncher's catalog reads one file of the release and uses it only when it starts
  every system the listing offers (ADD-SUPPORT.md, "A program for every system");
- everything the game writes is in {data} (RECOMPLAUNCHER_DATA, runtime/paths.c): the kept copy of the game and the
  game code built from it (extracted/, lasgame.so), larecomp.ini, save/, cache/ (shaders), the logs. Nothing under
  {install}, which an update replaces;
- system: the top file's, with a part for each system (Linux: glibc 2.35, as it is built on Ubuntu 22.04, and
  Vulkan 1.3);
- no AMD FSR (its anti-aliasing choice) and no HDR choice: AMD's DLLs are Windows-only, and HDR is untested on Linux.
"""
import json
import sys

src = json.load(open('recomplauncher.json', encoding='utf-8'))
d = dict(src)
prog = ['SMRPG-Recomp-Linux-x64.AppImage', 'AppRun'] + [p for p in src['start']['program'] if p.endswith('.exe')]
assert prog[2:] == ['game/smrpg-recomp.exe'] and src['prepare']['program'] == src['start']['program'], src['start']
d['prepare'] = dict(src['prepare'], program=prog,
                    done=['{data}/extracted/exefs/main', '{data}/extracted/lasgame.so'])
d['start'] = dict(src['start'], program=prog)
d['config'] = [dict(c, file=[{'path': '{data}/larecomp.ini'}]) for c in src['config']]
d['saves'] = ['{data}/save']
d['folders'] = {'game': [{'path': '{data}'}], 'saves': [{'path': '{data}/save'}], 'logs': [{'path': '{data}'}]}
assert d['system']['linux'] == {'glibc': '2.35', 'graphics': {'vulkan': '1.3'}}, d['system']
assert 'windows' in d['system'], d['system']
settings = []
for s in src['settings']:
    if s['id'] == 'hdr':
        continue
    if s['id'] == 'antialias':
        s = dict(s, choices=[c for c in s['choices'] if 'fsr' not in json.dumps(c).lower()])
        s.pop('help', None) if 'FSR' in s.get('help', '') else None
    settings.append(s)
d['settings'] = settings
# (every path the actions open or clear is a folder of `folders`: game/cache is {data}/cache)
for a in d.get('actions', []):
    for k in ('open', 'clear'):
        if k in a:
            assert a[k].split('/')[0] in d['folders'], a
text = json.dumps(d, ensure_ascii=False, indent=2) + '\n'
assert '{install}' not in text, 'the Linux build writes only to {data}'
# (the Windows program only in the program lists: no Windows path or choice anywhere else)
rest = json.dumps(dict(d, start=dict(d['start'], program=[]), prepare=dict(d['prepare'], program=[])))
assert '.exe' not in rest and 'FSR' not in text
open(sys.argv[1], 'w', encoding='utf-8', newline='\n').write(text)
print('launcher_json: %s (%d settings)' % (sys.argv[1], len(settings)))
