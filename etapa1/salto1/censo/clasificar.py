# Clasifica los bucles del censo por familia, según cómo usan la memoria.
import sys, collections
from capstone import Cs, CS_ARCH_X86, CS_MODE_64, CS_OP_MEM, CS_OP_REG, CS_AC_READ, CS_AC_WRITE
from capstone import x86_const as X
md = Cs(CS_ARCH_X86, CS_MODE_64); md.detail = True
FIXED = {X.X86_REG_RSP, X.X86_REG_RBP, X.X86_REG_RIP}
def canon(md_, r):
    if r == 0: return None
    n = md_.reg_name(r)
    m = {'al':'rax','ah':'rax','ax':'rax','eax':'rax','bl':'rbx','bh':'rbx','bx':'rbx','ebx':'rbx','cl':'rcx','ch':'rcx','cx':'rcx','ecx':'rcx',
         'dl':'rdx','dh':'rdx','dx':'rdx','edx':'rdx','sil':'rsi','si':'rsi','esi':'rsi','dil':'rdi','di':'rdi','edi':'rdi','bpl':'rbp','bp':'rbp','ebp':'rbp','spl':'rsp','sp':'rsp','esp':'rsp'}
    if n in m: return m[n]
    for s in ('d','w','b'):
        if n.startswith('r') and n.endswith(s) and n[1:-1].isdigit(): return n[:-1]
    return n
def classify(code, base):
    ins = list(md.disasm(code, base))
    if not ins or sum(i.size for i in ins) != len(code): return 'no decodifica', ins
    body, br = ins[:-1], ins[-1]
    names = [i.mnemonic for i in ins]
    if any(n.startswith(('call','ret','syscall','sysret','int','iret','hlt','in','out','rdmsr','wrmsr','cpuid','pause','lock','xchg','cmpxchg','rdtsc','mov cr')) for n in names): 
        if any(n.startswith(('pause','hlt')) for n in names): return 'espera (pause/hlt)', ins
        if any(n.startswith(('lock','xchg','cmpxchg')) for n in names): return 'atómica', ins
        if any(n in ('in','out','insb','outsb','rdmsr','wrmsr','rdtsc','cpuid') for n in names): return 'E/S o reloj', ins
        return 'llamada o salto interno', ins
    if any(i.group(X.X86_GRP_JUMP) for i in body): return 'llamada o salto interno', ins
    loads = stores = 0; fixed_only = True; mem_ops = []
    tainted = set()          # registros cuyo valor viene de memoria
    chase = False; data_exit = False; last_flags_tainted = False; simd = False
    for _ in range(2):       # dos vueltas: lo cargado en una iteración se usa en la siguiente
        for i in ins:
            if i.mnemonic.startswith(('lea','nop')):
                if i.mnemonic.startswith('lea'):
                    o = i.operands
                    srcs = {canon(md, o[1].mem.base), canon(md, o[1].mem.index)} - {None}
                    d = canon(md, o[0].reg)
                    if srcs & tainted: tainted.add(d)
                    else: tainted.discard(d)
                continue
            if any(canon(md, o.reg) and (canon(md,o.reg).startswith(('xmm','ymm','zmm'))) for o in i.operands if o.type == CS_OP_REG): simd = True
            rd, wr = i.regs_access()
            rd = {canon(md, r) for r in rd}; wr = {canon(md, r) for r in wr}
            mem_read = mem_write = False
            for o in i.operands:
                if o.type == CS_OP_MEM:
                    b, x = canon(md, o.mem.base), canon(md, o.mem.index)
                    if {b, x} & tainted: chase = True
                    is_fixed = (o.mem.base in FIXED or (o.mem.base == 0 and o.mem.index == 0)) and o.mem.index == 0
                    if not is_fixed: fixed_only = False
                    if o.access & CS_AC_READ: mem_read = True
                    if o.access & CS_AC_WRITE: mem_write = True
            if i.mnemonic.startswith(('push','pop')): 
                mem_write = i.mnemonic.startswith('push'); mem_read = not mem_write
            if _ == 1: loads += mem_read; stores += mem_write
            src_taint = mem_read or bool((rd - {'rsp'}) & tainted)
            writes_flags = 'rflags' in wr
            for r in wr - {'rflags', 'rsp'}:
                if src_taint: tainted.add(r)
                elif not (r in rd): tainted.discard(r)
            if writes_flags: last_flags_tainted = src_taint
        data_exit = last_flags_tainted
    if br.mnemonic.startswith(('loop','jrcxz','jecxz')): data_exit = False
    if loads == 0 and stores == 0: return ('SIMD sin memoria' if simd else 'solo registros'), ins
    if chase: return 'sigue punteros', ins
    if fixed_only: return ('celdas fijas (pila/globales), salida por dato' if data_exit else 'celdas fijas (pila/globales)'), ins
    if data_exit: return 'busca o compara (salida por dato)', ins
    if stores and not loads: return 'rellena (escribe por regla)', ins
    if stores and loads: return 'copia o transforma (lee y escribe)', ins
    return 'reduce (lee y acumula)', ins
def main(path, top=14):
    fam = collections.Counter(); ex = collections.defaultdict(list); total = rep = inloops = 0; nonstraight = 0
    for line in open(path):
        f = line.rstrip('\n').split('\t')
        if line.startswith('#'):
            total, rep, inloops = int(f[1]), int(f[3]), int(f[5]); continue
        tgt, brn, iters, steps, count, straight, hx = int(f[0],16), int(f[1],16), int(f[2]), int(f[3]), int(f[4]), f[5]=='1', f[6]
        if not straight or not hx:
            fam['cuerpo con ramas internas'] += steps; continue
        k, ins = classify(bytes.fromhex(hx), tgt)
        fam[k] += steps; ex[k].append((steps, iters, tgt, ins))
    listed = sum(fam.values())
    print(f'total_pasos={total} rep={rep} ({100*rep/total:.2f}%) en_bucles_cortos={inloops} ({100*inloops/total:.2f}%) listados={listed}')
    for k, v in fam.most_common():
        print(f'{100*v/total:6.2f}%  {v:>12}  {k}')
    for k, v in fam.most_common():
        for steps, iters, tgt, ins in sorted(ex[k], key=lambda e: -e[0])[:int(top) if k not in ('llamada o salto interno',) else 2]:
            print(f'\n## {k}: {steps} pasos, {iters} vueltas, {tgt:#x}')
            for i in ins: print(f'   {i.mnemonic} {i.op_str}')
if __name__ == '__main__': main(*sys.argv[1:])
