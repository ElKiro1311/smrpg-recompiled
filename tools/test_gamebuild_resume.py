"""Exercise the production C build scheduler with tiny generated programs and a real compiler.

Only process launching/resource lookup are bridged to Python. Generation, cancellation,
receipts, repair, linking and publication run through runtime/gamebuild.c and the real cache.
No game assets or downloaded toolchains are needed (CC/CXX default to clang/clang++).
"""
import ctypes as ct
import hashlib
import os
import re
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent.parent
BRIDGE = r'''
#include "platform.h"
#include <chrono>
#include <thread>
#include <filesystem>
#include <string>
#include <cstdio>
static std::string root;
static intptr_t (*start_cb)(const char *const *, const char *, bool);
static int (*wait_cb)(intptr_t, bool);
static void (*kill_cb)(intptr_t);
extern "C" void test_init(const char *r, intptr_t (*s)(const char *const *,const char *,bool),
                          int (*w)(intptr_t,bool), void (*k)(intptr_t)) { root=r;start_cb=s;wait_cb=w;kill_cb=k; }
extern "C" bool rt_resource(const char *,const char *dev,char *out,size_t n) {
    if(!dev)return false;
    std::string p=root+"/"+dev;
    return std::filesystem::exists(std::filesystem::u8path(p)) && snprintf(out,n,"%s",p.c_str())<(int)n;
}
extern "C" bool rt_dev_mode() { return false; }
extern "C" uint64_t plat_now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
extern "C" void plat_sleep_until_ns(uint64_t t) { auto now=plat_now_ns(); if(t>now)std::this_thread::sleep_for(std::chrono::nanoseconds(t-now)); }
extern "C" intptr_t plat_spawn(const char *const *a,const char *l,bool append) { return start_cb(a,l,append); }
extern "C" intptr_t plat_spawn_no_cfg(const char *const *a,const char *l,bool append,unsigned long *e) { if(e)*e=0; return start_cb(a,l,append); }
extern "C" int plat_proc_wait(intptr_t p,bool block) { return wait_cb(p,block); }
extern "C" void plat_proc_kill(intptr_t p) { kill_cb(p); }
'''
GENERATOR = r'''
import os,pathlib,sys,time
if sys.argv[1]=='--write-overrides':  # (SMRPG) gen.py --write-overrides <game_overrides.c> <exefs/main> <out>
    pathlib.Path(sys.argv[4]).write_text(pathlib.Path(sys.argv[2]).read_text())
    sys.exit(0)
name,source,base,out=sys.argv[1:5]
out=pathlib.Path(out);out.mkdir(parents=True,exist_ok=True)
giant='FIXTURE_GIANT' in os.environ and name=='main'
for i in range(3):
    text=f'int {name}_{i:03}(void) {{ return {i}; }}\n'
    if giant and i==2: text+='void f_1(int *c) {\n'+'    *c += 1;\n'*10000+'}\n'
    (out/f'{name}_{i:03}.c').write_text(text)
    if not giant: print(f'{name}: progress {i+1}/3 files {i+1}',file=sys.stderr,flush=True)
    time.sleep(.03)
if giant: print(f'{name}: progress 3/3 files 3',file=sys.stderr,flush=True)
(out/f'{name}_table.c').write_text(f'int {name}_table(void) {{ return 3; }}\n')
'''

with tempfile.TemporaryDirectory() as temporary:
    tmp = Path(temporary).resolve()
    resources, game = tmp/'resources', tmp/'game'
    (resources/'runtime/hle').mkdir(parents=True)
    (resources/'tools').mkdir()
    (resources/'build').mkdir()
    (game/'exefs').mkdir(parents=True)
    for name in ('cpu.h','simd.h','simd_fp.h','gamelib.h'):
        (resources/'runtime'/name).write_text('/* fixture header */\n')
    (resources/'tools/gamelib_entry.c').write_text('int cache_entry(void) { return 0; }\n')
    (resources/'tools/game_overrides.c').write_text('int cache_override(void) { return 1; }\n')
    (resources/'runtime/hle/hle_symbols.txt').write_text('fixture\n')
    main = b'NSO0' + bytes(0x3c) + bytes.fromhex('0123456789abcdef') + bytes(0x18) + b'fixture main'  # (the build ID: the library id)
    (game/'exefs/main').write_bytes(main)
    (game/'exefs/sdk').write_bytes(b'fixture sdk')
    generator = tmp/'generator.py'; generator.write_text(GENERATOR)
    cc = shlex.split(os.environ.get('CC','clang'))
    cxx = shlex.split(os.environ.get('CXX','clang++'))
    if os.name == 'nt' and not shutil.which(cc[0]) and Path(r'C:\msys64\ucrt64\bin').is_dir():
        os.environ['PATH'] = r'C:\msys64\ucrt64\bin;' + os.environ.get('PATH', '')
    compiler = shutil.which(cc[0]); assert compiler
    relocated = tmp/'relocated'/Path(compiler).name
    # The native helper receives its normal argv; the process bridge invokes the fixture script.
    os.environ['LARECOMP_GEN'] = str(generator)
    os.environ['LARECOMP_CC'] = compiler
    if os.name == 'nt':
        stub=tmp/'stub.c'; stub.write_text('int fixture_export;\n')
        subprocess.run(cc+[str(stub),'-shared','-Wl,--out-implib,'+str(resources/'build/smrpg-recomp.dll.a'),
                           '-o',str(tmp/'stub.dll')],check=True)
    objects=[]
    for source in ('runtime/gamebuild.c','runtime/log_redact.c','runtime/mem_info.c'):  # (mem_info.c: gamebuild_context's free memory)
        obj=tmp/(Path(source).stem+'.o'); objects.append(str(obj))
        subprocess.run(cc+['-std=gnu11','-fPIC','-Iruntime','-DGAMELIB_ID="cache-fixture"',
                           '-DGAMELIB_CFLAGS="-O0 -fPIC"','-DGAMELIB_SHARED="-shared"',
                           '-c',source,'-o',str(obj)],cwd=ROOT,check=True)
    bridge=tmp/'bridge.cpp'; bridge.write_text(BRIDGE)
    libfile=tmp/('scheduler.dll' if os.name=='nt' else 'scheduler.so')
    subprocess.run(cxx+['-shared','-fPIC','-pthread','-std=c++17','-Iruntime','-x','c++',str(bridge),
                        'runtime/build_cache.cpp','-x','none',*objects,'-o',str(libfile)]+
                   (['-Wl,--export-all-symbols'] if os.name=='nt' else []),cwd=ROOT,check=True)
    dll_search = os.add_dll_directory(str(Path(compiler).parent)) if os.name == 'nt' else None
    library=ct.CDLL(str(libfile))
    SPAWN=ct.CFUNCTYPE(ct.c_ssize_t,ct.POINTER(ct.c_char_p),ct.c_char_p,ct.c_bool)
    WAIT=ct.CFUNCTYPE(ct.c_int,ct.c_ssize_t,ct.c_bool)
    KILL=ct.CFUNCTYPE(None,ct.c_ssize_t)
    PROGRESS=ct.CFUNCTYPE(None,ct.c_double,ct.c_char_p)
    CANCEL=ct.CFUNCTYPE(ct.c_bool)
    class Options(ct.Structure):
        _fields_=[('progress',PROGRESS),('jobs',ct.c_int),('cancelled',CANCEL)]
    processes={}; launched=[]; every_compile=[]; next_id=0; fail_compile=False; fail_link=False
    @SPAWN
    def spawn(args, log, append):
        global next_id, fail_compile, fail_link
        command=[];i=0
        while args[i]: command.append(args[i].decode()); i+=1
        launched.append(command.copy())
        if '-c' in command: every_compile.append(command.copy())
        # The relocated compiler has identical bytes; invoke the installed copy with its platform resources.
        if command[0] == str(relocated): command[0] = compiler
        if command[0]==str(generator): command=[sys.executable,*command]
        elif (fail_compile and '-c' in command) or (fail_link and '-c' not in command):
            fail_compile=fail_link=False
            command=[sys.executable,'-c','import sys;print("synthetic failure");sys.exit(7)']
        stream=open(log.decode(),'ab' if append else 'wb')
        try:
            p=subprocess.Popen(command,stdout=stream,stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0,
                start_new_session=os.name!='nt')
        finally: stream.close()
        next_id+=1; processes[next_id]=p; return next_id
    @WAIT
    def wait(pid,block):
        p=processes[pid]; result=p.wait() if block else p.poll()
        if result is None:return -1
        del processes[pid];return result
    @KILL
    def kill(pid):
        p=processes.pop(pid)
        if p.poll() is None:
            if os.name=='nt': subprocess.run(['taskkill','/PID',str(p.pid),'/T','/F'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            else: os.killpg(p.pid,signal.SIGKILL)
        p.wait()
    progress_log=[]
    @PROGRESS
    def progress(fraction,step): progress_log.append((fraction,step.decode()))
    cancel_enabled=True
    work=game/'.gamebuild'
    @CANCEL
    def cancelled():
        return (cancel_enabled and (work/'main.generation').exists() and (work/'sdk.generation').exists()
                and len(list(work.glob('*.receipt')))>=2)
    options=Options(progress,1,cancelled)
    library.test_init.argtypes=[ct.c_char_p,SPAWN,WAIT,KILL]
    library.test_init(str(resources).encode(),spawn,wait,kill)
    library.gamebuild_run.argtypes=[ct.c_char_p,ct.POINTER(Options),ct.c_void_p,ct.c_size_t]
    library.gamebuild_run.restype=ct.c_bool
    why=ct.create_string_buffer(1024)
    def run():
        launched.clear();progress_log.clear();why.value=b''
        return library.gamebuild_run(str(game).encode(),ct.byref(options),why,len(why))
    def compiles(): return [a for a in launched if '-c' in a]
    def generators(): return [a for a in launched if a[0]==str(generator) and '--write-overrides' not in a]
    try:
        # How many compilers at once (issue #39): the threads, the GB of RAM minus 2, and what the free memory holds
        jobs=library.gamebuild_jobs
        jobs.argtypes=[ct.c_int,ct.c_longlong,ct.c_longlong]; jobs.restype=ct.c_int
        MB,GB=1<<20,1<<30
        handheld=15568*MB  # the reporter's: 16 threads, "15.2 GB RAM"
        assert jobs(16,handheld,3*GB)<=4 and jobs(16,handheld,3*GB)>=1  # little free memory: fewer than the RAM's 13
        assert jobs(16,handheld,6*GB)<13
        assert jobs(16,handheld,200*MB)==1 and jobs(16,handheld,1)==1
        assert jobs(16,handheld,10410*MB)==13  # what was free on the reporter's: it holds them
        assert jobs(16,64*GB,56*GB)==16 and jobs(32,128*GB,100*GB)==32  # memory to spare: as before
        assert jobs(16,handheld,0)==13 and jobs(16,handheld,-1)==13  # not known (macOS): as before
        assert jobs(16,4*GB,0)==2 and jobs(16,2*GB,0)==1 and jobs(16,0,0)==2 and jobs(0,handheld,0)==1
        # Simulated 8 GB PC (issue #38): free memory caps concurrency (768 MB each) so preparing avoids swapping
        pc8=8*GB
        assert jobs(16,pc8,6*GB)==6  # plenty free: capped by RAM - 2
        assert jobs(16,pc8,4*GB)==5  # 4 GB / 768 MB = 5
        assert jobs(16,pc8,3*GB)==4  # 3 GB / 768 MB = 4 (old installer gave 6)
        assert jobs(16,pc8,2*GB)==2  # 2 GB / 768 MB = 2 (old installer gave 4)
        assert jobs(16,pc8,1536*MB)==2
        assert jobs(16,pc8,1*GB)==1  # 1 GB / 768 MB = 1 (old installer gave 2)
        assert jobs(16,pc8,500*MB)==1
        assert jobs(4,pc8,6*GB)==4  # capped by CPU threads
        assert jobs(16,7800*MB,3*GB)==4  # ~7.6 GB usable RAM, 3 GB free
        # Which piece goes next (issue #39): the ones with a big function first, the biggest first, with only so many of
        # the really heavy ones at once (their compilers take gigabytes); the rest in the order they came
        max_heavy=library.gamebuild_max_heavy
        max_heavy.argtypes=[ct.c_int]; max_heavy.restype=ct.c_int
        assert max_heavy(13)==3 and max_heavy(16)==4 and max_heavy(12)==3
        assert max_heavy(8)==2 and max_heavy(7)==1 and max_heavy(1)==1 and max_heavy(0)==1
        pick=library.gamebuild_pick
        pick.argtypes=[ct.POINTER(ct.c_ulonglong),ct.c_int,ct.c_int,ct.c_int]; pick.restype=ct.c_int
        def next_of(sizes,heavy,most): return pick((ct.c_ulonglong*len(sizes))(*sizes),len(sizes),heavy,most)
        assert next_of([0,0,200000,0,900000],0,3)==4 and next_of([0,0,200000,0,900000],2,3)==4
        assert next_of([0,0,200000,0,900000],3,3)==2  # enough heavy ones already: the next big one
        assert next_of([0,900000,0],3,3)==0 and next_of([200000,400000],3,3)==1
        assert next_of([900000,700000],3,3)==1  # only heavy ones left: the lightest, no compiler stands idle
        assert next_of([0,0],0,3)==0 and next_of([],0,3)==-1
        assert not run() and b'cancelled' in why.value,why.value
        assert (work/'in-progress').exists()
        # No debug info in the game code (issue #39: it made up most of the Linux library and a good part of the build):
        # -g0, and as the last -g option, so that none of the flags before it brings it back
        def without_debug(a): return [x for x in a if x.startswith('-g')][-1:]==['-g0']
        assert compiles() and all(map(without_debug,compiles())),compiles()[0]
        saved=len(list(work.glob('*.receipt'))); assert 0<saved<10
        cancel_enabled=False
        assert run(),why.value
        # The progress says which step it is on (issue #39): how many files compiled of how many, and linking at the end
        steps=[s for _,s in progress_log]
        counts=[m for s in steps if (m:=re.fullmatch(r'Compiling (\d+) of (\d+) files\.\.\.',s))]
        assert counts,steps
        assert all(int(m.group(1))<=int(m.group(2)) for m in counts) and int(counts[-1].group(2))==10,steps  # entry+overrides+3+1+3+1
        assert 'Linking...' in steps,steps
        assert not generators() and len(compiles())==11-saved
        assert not (work/'main').exists() and not (work/'sdk').exists() and not (work/'in-progress').exists()
        output=next(p for p in game.glob('lasgame.*') if p.suffix!='.id')
        before=hashlib.sha256(output.read_bytes()).digest()
        (work/'main_000.o').write_bytes(b'corrupt')
        assert run(),why.value
        assert len(compiles())==2 and len(generators())==2
        (work/'main').mkdir()
        (work/'main/main_000.c').write_text('corrupt source\n')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1
        before=hashlib.sha256(output.read_bytes()).digest() # PE link timestamps may differ after a successful relink
        fail_link=True
        assert not run() and b'link' in why.value,why.value
        assert not (work/'in-progress').exists()
        assert hashlib.sha256(output.read_bytes()).digest()==before
        (work/'sdk_000.o').write_bytes(b'corrupt')
        fail_compile=True
        assert not run(),why.value
        assert hashlib.sha256(output.read_bytes()).digest()==before
        assert run(),why.value
        assert len(compiles())==2 and not generators()
        (game/'exefs/main').write_bytes(main+b'changed input')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1
        # A generator change that alters only one chunk (e.g. patches.py) keeps the unchanged objects.
        generator.write_text(GENERATOR.replace(
            "text=f'int {name}_{i:03}(void) {{ return {i}; }}\\n'",
            "text=f'int {name}_{i:03}(void) {{ return {i + (10 if name==\"main\" and i==0 else 0)}; }}\\n'"))
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==2
        rebuilt=sorted(Path(a[a.index('-c')+1]).name for a in compiles())
        assert rebuilt==['gamelib_entry.c','main_000.c'],rebuilt
        relocated.parent.mkdir()
        shutil.copy(compiler, relocated) # contents/mode only; macOS system file flags are not part of the identity
        os.environ['LARECOMP_CC'] = str(relocated)
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1 # moving the same binary does not recompile every object
        (resources/'runtime/cpu.h').write_text('/* changed header */\n')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==10
        os.environ['FIXTURE_GIANT']='1'
        shutil.copytree(game/'exefs',tmp/'game2'/'exefs')
        first, game = game, tmp/'game2'
        assert run(),why.value
        order=[Path(a[a.index('-c')+1]).name for a in compiles()]
        assert len(order)==10 and order.index('main_002.c')<order.index('main_000.c')<order.index('main_001.c'),order
        game=first
        assert all(map(without_debug,every_compile))
        print('Build scheduler: cancellation/resume, cleanup, repair, failed-build preservation, compiler relocation and invalidation passed')
    finally:
        for pid in list(processes): kill(pid)
        if os.name=='nt':
            import _ctypes
            _ctypes.FreeLibrary(library._handle)
            dll_search.close()
