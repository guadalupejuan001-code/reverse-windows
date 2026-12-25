#!/usr/bin/env python3
"""Motor OpenGL Mundo X (camino A), paso 2a: sombreadores TGSI (texto) -> GLSL de Vulkan.
Todo registro es uvec4 de bits exactos; las operaciones de coma flotante pasan por
uintBitsToFloat/floatBitsToUint, así las máscaras 0xffffffff no dependen de cómo se copie un NaN."""
import re, sys
SEM_LOC = {}
def loc(sem, idx):
    if sem == 'GENERIC': return idx
    base = {'COLOR': 40, 'BCOLOR': 44, 'TEXCOORD': 48, 'FOG': 60, 'PCOORD': 61}.get(sem, 62)
    return base + idx
def reg(tok):
    t = tok.strip()
    m = re.match(r'^(-?)(\|?)([A-Z]+)\[ADDR\[(\d+)\]\.([xyzw])(?:\+(\d+))?\](?:\.([xyzw]+))?(\|?)$', t)
    if m:  # indirecto: CONST[ADDR[0].x+N]
        return dict(neg=bool(m.group(1)), abs=bool(m.group(2)), file=m.group(3), idx=int(m.group(6) or 0), sw=m.group(7), ind=(int(m.group(4)), m.group(5)))
    m = re.match(r'^(-?)(\|?)([A-Z]+)\[(\d+)\](?:\[(\d+)\])?(?:\.([xyzw]+))?(\|?)$', t)
    if not m: raise ValueError('operando: ' + tok)
    return dict(neg=bool(m.group(1)), abs=bool(m.group(2)), file=m.group(3), idx=int(m.group(4)), sw=m.group(6), ind=None)
class Sh:
    def __init__(self, text):
        self.lines = [l.rstrip() for l in text.strip().split('\n') if l.strip()]
        self.kind = self.lines[0].strip()
        self.ins, self.outs, self.consts, self.temps, self.imms, self.samps, self.sv = {}, {}, 0, 0, {}, set(), {}
        self.addrs = set()
        self.body = []
    def name(self, r):
        f, i = r['file'], r['idx']
        if f == 'TEMP': return 't%d' % i
        if f == 'IMM': return 'imm%d' % i
        if f == 'CONST' and r.get('ind'): return 'cb.c[int(addr%d.%s) + %d]' % (r['ind'][0], r['ind'][1], i)
        if f == 'CONST': return 'cb.c[%d]' % i
        if f == 'IN': return 'in%d' % i
        if f == 'OUT': return 'o%d' % i
        if f == 'SV': return 'sv%d' % i
        if f == 'ADDR': return 'addr%d' % i
        raise ValueError(f)
    def src(self, tok, kind='u'):
        r = reg(tok); e = self.name(r)
        e = '%s.%s' % (e, (r['sw'] or 'xyzw').ljust(4, (r['sw'] or 'w')[-1])[:4]) if r['sw'] else e
        if kind == 'f':
            e = 'uintBitsToFloat(%s)' % e
            if r['abs']: e = 'abs(%s)' % e
            if r['neg']: e = '(-%s)' % e
        elif kind == 'i':
            e = 'ivec4(%s)' % e
            if r['neg']: e = '(-%s)' % e
        return e
    def assign(self, dtok, expr, kind):
        r = reg(dtok); mask = r['sw'] or 'xyzw'
        bits = {'f': 'floatBitsToUint(%s)', 'i': 'uvec4(%s)', 'u': '%s'}[kind] % expr
        return '{ uvec4 r_ = %s; %s.%s = r_.%s; }' % (bits, self.name(r), mask, mask)
    def emit(self):
        ind = 1
        for l in self.lines[1:]:
            s = l.strip()
            if s.startswith('PROPERTY'): continue
            m = re.match(r'^DCL (\w+)\[(\d+)(?:\.\.(\d+))?\](?:\.[xyzw]+)?(?:, *(\w+)(?:\[(\d+)\])?)?(.*)$', s)
            if m:
                f, a, b, sem, si = m.group(1), int(m.group(2)), int(m.group(3) or m.group(2)), m.group(4), int(m.group(5) or 0)
                if f == 'IN': self.ins[a] = (sem, si)
                elif f == 'OUT': self.outs[a] = (sem, si)
                elif f == 'CONST': self.consts = max(self.consts, b + 1)
                elif f == 'TEMP': self.temps = max(self.temps, b + 1)
                elif f == 'SAMP': [self.samps.add(i) for i in range(a, b + 1)]
                elif f == 'SV': self.sv[a] = sem
                elif f in ('SVIEW', 'ADDR'): pass
                else: raise ValueError('DCL ' + s)
                continue
            m = re.match(r'^IMM\[(\d+)\] (\w+) *\{(.*)\}$', s)
            if m:
                vals = [v.strip() for v in m.group(3).split(',')]
                if m.group(2) == 'UINT32': e = 'uvec4(%s)' % ', '.join(v + 'u' for v in vals)
                elif m.group(2) == 'INT32': e = 'uvec4(ivec4(%s))' % ', '.join(vals)
                else: e = 'floatBitsToUint(vec4(%s))' % ', '.join(vals)
                self.imms[int(m.group(1))] = e; continue
            m = re.match(r'^\d+: *(\w+)(?: +(.*?))?(?: *:\d+)?$', s)
            if not m: raise ValueError('linea: ' + s)
            op, rest = m.group(1), (m.group(2) or '')
            a = [x.strip() for x in rest.split(',')] if rest else []
            P = '  ' * ind
            F = lambda i: self.src(a[i], 'f'); U = lambda i: self.src(a[i], 'u'); I = lambda i: self.src(a[i], 'i')
            mask = lambda c: 'mix(uvec4(0u), uvec4(0xffffffffu), %s)' % c
            if op == 'END': break
            if op == 'BGNLOOP': self.body.append(P + 'while (true) {'); ind += 1; continue
            if op == 'ENDLOOP': ind -= 1; self.body.append('  ' * ind + '}'); continue
            if op == 'BRK': self.body.append(P + 'break;'); continue
            if op == 'CONT': self.body.append(P + 'continue;'); continue
            if op == 'UARL': r_ = reg(a[0]); self.addrs.add(r_['idx']); self.body.append(P + self.assign(a[0], U(1), 'u')); continue
            if op == 'ARL': r_ = reg(a[0]); self.addrs.add(r_['idx']); self.body.append(P + self.assign(a[0], 'ivec4(floor(%s))' % F(1), 'i')); continue
            if op == 'UIF': self.body.append(P + 'if (%s.x != 0u) {' % U(0)); ind += 1; continue
            if op == 'IF': self.body.append(P + 'if (%s.x != 0.0) {' % F(0)); ind += 1; continue
            if op == 'ELSE': ind -= 1; self.body.append('  ' * ind + '} else {'); ind += 1; continue
            if op == 'ENDIF': ind -= 1; self.body.append('  ' * ind + '}'); continue
            fl = {'MOV': None, 'MUL': '%s * %s', 'ADD': '%s + %s', 'DIV': '%s / %s', 'MAX': 'max(%s, %s)', 'MIN': 'min(%s, %s)',
                  'RCP': '(vec4(1.0) / %s)', 'FRC': 'fract(%s)', 'LRP': 'mix(%s, %s, %s)', 'ABS': 'abs(%s)', 'FLR': 'floor(%s)', 'SQRT': 'sqrt(%s)', 'RSQ': 'inversesqrt(%s)'}
            if op == 'MOV': self.body.append(P + self.assign(a[0], U(1), 'u')) if not (reg(a[1])['neg'] or reg(a[1])['abs']) else self.body.append(P + self.assign(a[0], F(1), 'f'))
            elif op == 'LRP': self.body.append(P + self.assign(a[0], 'mix(%s, %s, %s)' % (F(3), F(2), F(1)), 'f'))
            elif op in fl: self.body.append(P + self.assign(a[0], fl[op] % tuple(F(i) for i in range(1, len(a))), 'f'))
            elif op in ('FSLT', 'FSGE', 'FSEQ', 'FSNE'):
                c = {'FSLT': 'lessThan', 'FSGE': 'greaterThanEqual', 'FSEQ': 'equal', 'FSNE': 'notEqual'}[op]
                self.body.append(P + self.assign(a[0], mask('%s(%s, %s)' % (c, F(1), F(2))), 'u'))
            elif op in ('USEQ', 'USNE', 'USLT', 'USGE'):
                c = {'USEQ': 'equal', 'USNE': 'notEqual', 'USLT': 'lessThan', 'USGE': 'greaterThanEqual'}[op]
                self.body.append(P + self.assign(a[0], mask('%s(%s, %s)' % (c, U(1), U(2))), 'u'))
            elif op in ('ISGE', 'ISLT'):
                c = {'ISGE': 'greaterThanEqual', 'ISLT': 'lessThan'}[op]
                self.body.append(P + self.assign(a[0], mask('%s(%s, %s)' % (c, I(1), I(2))), 'u'))
            elif op == 'UCMP': self.body.append(P + self.assign(a[0], 'mix(%s, %s, notEqual(%s, uvec4(0u)))' % (U(3), U(2), U(1)), 'u'))
            elif op == 'NOT': self.body.append(P + self.assign(a[0], '~%s' % U(1), 'u'))
            elif op == 'AND': self.body.append(P + self.assign(a[0], '%s & %s' % (U(1), U(2)), 'u'))
            elif op == 'OR': self.body.append(P + self.assign(a[0], '%s | %s' % (U(1), U(2)), 'u'))
            elif op == 'ISHR': self.body.append(P + self.assign(a[0], '%s >> %s' % (I(1), I(2)), 'i'))
            elif op == 'USHR': self.body.append(P + self.assign(a[0], '%s >> %s' % (U(1), U(2)), 'u'))
            elif op == 'SHL': self.body.append(P + self.assign(a[0], '%s << %s' % (U(1), U(2)), 'u'))
            elif op == 'I2F': self.body.append(P + self.assign(a[0], 'vec4(%s)' % I(1), 'f'))
            elif op == 'U2F': self.body.append(P + self.assign(a[0], 'vec4(%s)' % U(1), 'f'))
            elif op == 'F2I': self.body.append(P + self.assign(a[0], 'ivec4(%s)' % F(1), 'i'))
            elif op == 'F2U': self.body.append(P + self.assign(a[0], 'uvec4(%s)' % F(1), 'u'))
            elif op == 'UADD': self.body.append(P + self.assign(a[0], '%s + %s' % (U(1), U(2)), 'u'))
            elif op == 'UMUL': self.body.append(P + self.assign(a[0], '%s * %s' % (U(1), U(2)), 'u'))
            elif op == 'TEX':
                s_ = reg(a[2])['idx']
                self.body.append(P + self.assign(a[0], 'texture(samp%d, (%s).xy)' % (s_, F(1)), 'f'))
            else: raise ValueError('operacion sin regla: ' + op)
        vert = self.kind == 'VERT'
        o = ['#version 450']
        stage = 0 if vert else 1
        if self.consts: o.append('layout(set = 0, binding = %d, std140) uniform CB { uvec4 c[%d]; } cb;' % (stage, self.consts))
        for s_ in sorted(self.samps): o.append('layout(set = 1, binding = %d) uniform sampler2D samp%d;' % (stage * 16 + s_, s_))
        pre, post = [], []
        for i, (sem, si) in sorted(self.ins.items()):
            if vert: o.append('layout(location = %d) in vec4 a%d;' % (i, i)); pre.append('  uvec4 in%d = floatBitsToUint(a%d);' % (i, i))
            elif sem == 'POSITION': pre.append('  uvec4 in%d = floatBitsToUint(gl_FragCoord);' % i)
            else: o.append('layout(location = %d) in vec4 v%d;' % (loc(sem, si), i)); pre.append('  uvec4 in%d = floatBitsToUint(v%d);' % (i, i))
        for i, (sem, si) in sorted(self.outs.items()):
            pre.append('  uvec4 o%d = uvec4(0u);' % i)
            if vert and sem == 'POSITION': post.append('  gl_Position = uintBitsToFloat(o%d);' % i)
            elif vert: o.append('layout(location = %d) out vec4 w%d;' % (loc(sem, si), i)); post.append('  w%d = uintBitsToFloat(o%d);' % (i, i))
            elif sem == 'COLOR': o.append('layout(location = %d) out vec4 color%d;' % (si, i)); post.append('  color%d = uintBitsToFloat(o%d);' % (i, i))
            else: raise ValueError('salida ' + str(sem))
        for i, sem in sorted(self.sv.items()):
            pre.append('  uvec4 sv%d = uvec4(uint(%s));' % (i, {'VERTEXID': 'gl_VertexIndex', 'INSTANCEID': 'gl_InstanceIndex'}[sem]))
        for i, e in sorted(self.imms.items()): pre.append('  const uvec4 imm%d = %s;' % (i, e))
        for i in range(self.temps): pre.append('  uvec4 t%d = uvec4(0u);' % i)
        for i in sorted(self.addrs): pre.append('  uvec4 addr%d = uvec4(0u);' % i)
        return '\n'.join(o + ['void main() {'] + pre + self.body + post + ['}']) + '\n'
if __name__ == '__main__':
    text = open(sys.argv[1]).read(); out = sys.argv[2]
    parts = re.split(r'^=== tipo (\d+), .*$', text, flags=re.M)
    n = 0
    for i in range(1, len(parts), 2):
        sh = Sh(parts[i + 1]); g = sh.emit()
        ext = 'vert' if sh.kind == 'VERT' else 'frag'
        open('%s/s%02d.%s' % (out, n, ext), 'w').write(g); n += 1
    print('sombreadores traducidos:', n)
