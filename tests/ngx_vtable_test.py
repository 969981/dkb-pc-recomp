"""The vtable slots through which runtime/vk_dlss.c and runtime/vk_dlssg.cpp call NGX's parameter object, without NGX
or a GPU.

NVSDK_NGX_Parameter is a C++ class with virtual methods only, and this runtime has no NVIDIA header, so each helper
casts slot N of the object's vtable to the overload it means. Where the slots are depends on the compiler that built
the NGX core. MSVC (_nvngx.dll, Windows) lays an overload set out in reverse declaration order, which puts Set(name, T)
at slots 0 to 7 for void *, ID3D12Resource *, ID3D11Resource *, int, unsigned, double, float and unsigned long long,
and Get(name, T *) eight slots later. GCC (libnvidia-ngx.so.1, Linux) follows the Itanium C++ ABI, which keeps
declaration order: the same eight from unsigned long long at 0 to void * at 7, and Get eight slots later. A wrong
number compiles and calls another overload at run time (an int read as a float, a pointer stored as an integer), so
this reads every `slot(p, N)` cast in both files and checks N against the type the cast passes.

A cast may give its slot as a number, which is MSVC's (vk_dlssg.cpp is Windows-only), or as a name (SLOT_SET_I). A file
with named slots carries two `enum { SLOT_... }` lines, one in an `#ifdef _WIN32` branch, checked against MSVC's layout,
and one in that branch's `#else`, checked against the Itanium layout; each named cast is checked against both.

It also checks each file's Shutdown1 type: the DLL's export takes an out pointer after the device, which NVIDIA's header
leaves out, and stores through it unconditionally; declared with the device alone, the call writes through whatever
the second argument register holds (a crash in NVSDK_NGX_D3D12_Shutdown1 writing address 0).

Usage: python tests/ngx_vtable_test.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FILES = [ROOT / 'runtime' / 'vk_dlss.c', ROOT / 'runtime' / 'vk_dlssg.cpp']
BOTH_CORES = {'vk_dlss.c'}   # loads the core on Windows and Linux: its slots must be named, with both layouts

MSVC = {'void *': 0, 'ID3D12Resource *': 1, 'ID3D11Resource *': 2, 'int': 3, 'unsigned': 4, 'double': 5, 'float': 6,
        'unsigned long long': 7}
ITANIUM = {t: 7 - n for t, n in MSVC.items()}
# ((R (*)(NgxParam *, const char *, T))slot(p, N)): the cast's last parameter type and the slot, a number or a name
SHUTDOWN = re.compile(r'typedef NgxResult \(\*PfnShutdown\)\(([^)]*)\);')
CAST = re.compile(r'\(\(\w+ \(\*\)\(NgxParam \*, const char \*, ([^)]+?)\)\)slot\(p, (\w+)\)\)')
ENUM = re.compile(r'enum \{ (SLOT_\w+ = \d+(?:, SLOT_\w+ = \d+)*) \};')


def expected(t, layout):
    """The slot layout gives the overload whose value parameter is t: a Set's type, or a Get's (that type and one more
    '*', eight slots later). Set(void *) and Set(ID3D12Resource *) are matched before their Gets' shape."""
    t = re.sub(r'\s*\*', ' *', ' '.join(t.split())).replace('* *', '**')
    if t in layout:
        return layout[t]
    if t.endswith('*'):
        inner = t[:-1].rstrip()
        if inner in layout:
            return layout[inner] + 8
    return None


def branch_at(text, pos):
    """The innermost preprocessor conditional open at pos: its opening line and whether pos is past its #else."""
    stack = []
    for line in text[:pos].splitlines():
        s = line.strip()
        if re.match(r'#\s*if(def|ndef)?\b', s):
            stack.append([s.split('//')[0].strip(), False])
        elif re.match(r'#\s*el', s) and stack:
            stack[-1][1] = True
        elif re.match(r'#\s*endif\b', s) and stack:
            stack.pop()
    return tuple(stack[-1]) if stack else None


def main():
    bad, seen = [], 0
    for f in FILES:
        text = f.read_text(encoding='utf-8')
        line_of = lambda pos: text.count('\n', 0, pos) + 1  # noqa: E731
        enums = []   # (layout name, layout, {SLOT_x: n})
        for m in ENUM.finditer(text):
            branch = branch_at(text, m.start())
            if not branch or branch[0] != '#ifdef _WIN32':
                bad.append(f'{f.name}:{line_of(m.start())}: slot enum not in an #ifdef _WIN32 branch or its #else')
                continue
            name, layout = ('Itanium', ITANIUM) if branch[1] else ('MSVC', MSVC)
            enums.append((name, layout, {k: int(v) for k, v in re.findall(r'(SLOT_\w+) = (\d+)', m.group(1))}))
        named = False
        for m in CAST.finditer(text):
            seen += 1
            t, n = m.group(1), m.group(2)
            where = f'{f.name}:{line_of(m.start())}'
            if n.isdigit():
                if f.name in BOTH_CORES:
                    bad.append(f'{where}: slot {n} is a number, which holds for MSVC only; name it (SLOT_...)')
                    continue
                want = expected(t, MSVC)
                if want != int(n):
                    bad.append(f'{where}: slot {n} for {t!r}, MSVC layout gives {want}')
                continue
            named = True
            for name, layout, slots in enums:
                want = expected(t, layout)
                if slots.get(n) != want:
                    bad.append(f'{where}: {n} is {slots.get(n)} in the {name} enum for {t!r}, its layout gives {want}')
        if (named or f.name in BOTH_CORES) and sorted(name for name, _, _ in enums) != ['Itanium', 'MSVC']:
            bad.append(f'{f.name}: named slots need one MSVC and one Itanium enum, found {[e[0] for e in enums]}')
        shutdowns = SHUTDOWN.findall(text)
        if len(shutdowns) != 1 or len(shutdowns[0].split(',')) != 2 or not shutdowns[0].split(',')[1].strip().startswith('unsigned *'):
            bad.append(f'{f.name}: PfnShutdown is {shutdowns}, not (device, unsigned *left)')
    if seen < 6:
        bad.append(f'only {seen} slot casts found: the pattern no longer matches the helpers')
    for b in bad:
        print(b)
    print(f'{seen} slot casts checked, {len(bad)} wrong')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
