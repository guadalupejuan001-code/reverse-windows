import random,sys
random.seed(int(sys.argv[1])); N=int(sys.argv[2])
u1="MOV RCP RSQ SQRT FRC FLR ABS EX2 LG2 COS SIN CEIL ROUND TRUNC SSG NOT I2F U2F F2I F2U INEG IABS ISSG BREV POPC LSB UMSB IMSB ARR LIT".split()
u2="MUL ADD SUB DIV MAX MIN POW DP2 DP3 DP4 DPH DST XPD SLT SGE SEQ SGT SLE SNE FSLT FSGE FSEQ FSNE USEQ USNE USLT USGE ISGE ISLT AND OR XOR UADD UMUL USHR SHL ISHR IDIV MOD UDIV UMOD IMAX IMIN UMAX UMIN".split()
u3="MAD FMA LRP CMP UCMP UMAD".split()
fragonly="DDX DDY DDX_FINE DDY_FINE".split()
def sw(): return ''.join(random.choice('xyzw') for _ in range(4)) if random.random()<.7 else random.choice('xyzw')*4
def wm():
    m=''.join(c for c in 'xyzw' if random.random()<.6); return m or 'x'
def src(vert):
    k=random.random()
    r=('TEMP[%d]'%random.randrange(4)) if k<.5 else ('IMM[%d]'%random.randrange(2)) if k<.65 else ('CONST[%d]'%random.randrange(4)) if k<.8 else ('IN[%d]'%random.randrange(2))
    r+='.'+sw()
    if random.random()<.1: r='-'+r
    return r
def dst(): return ('TEMP[%d]'%random.randrange(4) if random.random()<.8 else 'OUT[0]')+'.'+wm()
out=[]
for n in range(N):
    vert=random.random()<.4
    L=[('VERT' if vert else 'FRAG')]
    if vert: L+=['DCL IN[0]','DCL IN[1]','DCL OUT[0], POSITION','DCL OUT[1], GENERIC[0]']
    else: L+=['PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1','DCL IN[0], GENERIC[0], PERSPECTIVE','DCL IN[1], GENERIC[1], LINEAR','DCL OUT[0], COLOR','DCL SAMP[0]','DCL SVIEW[0], 2D, FLOAT']
    L+=['DCL CONST[0..3]','DCL TEMP[0..3], LOCAL','DCL ADDR[0]','IMM[0] FLT32 {    0.5000,     2.0000,    -1.0000,     0.0000}','IMM[1] UINT32 {3, 1, 7, 31}']
    body=[];depth=[]
    for i in range(random.randrange(4,30)):
        k=random.random()
        if k<.08 and len(depth)<3: body.append(random.choice(['UIF','IF'])+' '+src(vert)+' :0'); depth.append('if')
        elif k<.11 and depth and depth[-1]=='if': body.append('ELSE :0'); depth[-1]='else'
        elif k<.17 and depth and depth[-1] in('if','else'): body.append('ENDIF'); depth.pop()
        elif k<.20 and len(depth)<3: body.append('BGNLOOP :0'); depth.append('loop')
        elif k<.25 and depth and depth[-1]=='loop': body.append('UIF '+src(vert)+' :0'); body.append(random.choice(['BRK','CONT'])); body.append('ENDIF'); body.append('ENDLOOP :0'); depth.pop()
        elif k<.28 and not vert: body.append('KILL_IF '+src(vert)); 
        elif k<.29 and not vert: body.append('UIF '+src(vert)+' :0'); body.append(random.choice(['KILL','RET'])); body.append('ENDIF')
        elif k<.36: body.append(random.choice(['TEX','TXP','TXL','TXF','TXQ']+([] if vert else ['TXB']))+' '+dst()+', '+src(vert)+', SAMP[0], 2D') if not vert else body.append('UARL ADDR[0].x, '+src(vert)) or body.append('MOV '+dst()+', CONST[ADDR[0].x+1].'+sw())
        else:
            ops=u1*2+u2*2+u3+([] if vert else fragonly); o=random.choice(ops)
            n_=1 if o in u1 else 2 if o in u2 else 3 if o in u3 else 1
            body.append(o+' '+dst()+', '+', '.join(src(vert) for _ in range(n_)))
    while depth:
        d=depth.pop(); body.append('ENDIF' if d!='loop' else 'BRK'); 
        if d=='loop': body.append('ENDLOOP :0')
    body.append('END')
    L+=['%3d: %s'%(i,b) for i,b in enumerate(body)]
    out.append('=== tipo %d, 0 bytes\n'%(0 if vert else 1)+'\n'.join(L)+'\n')
open(sys.argv[3],'w').write(''.join(out))
