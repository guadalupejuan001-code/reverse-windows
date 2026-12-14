"""Rebuild the two pinned releases. Only the measurement harness stops at handoff."""
from pathlib import Path
import sys
src,dest=map(Path,sys.argv[1:])
dest.mkdir(parents=True,exist_ok=True)
def replace(text,old,new):
    if text.count(old)!=1:raise ValueError(old)
    return text.replace(old,new)
driver=replace((src/'arranque.cpp').read_text(),'if(fs::exists(disk/"detener")) break;', 'if(exit_ms.load()>=0 || fs::exists(disk/"detener")) break;')
driver=replace(driver,'emit(out/"fin",step==', 'emit(out/"fin",exit_ms.load()>=0?"ExitBootServices":step==')
(dest/'arranque.cpp').write_text(driver)
script=(src/'compilar.sh').read_text()
(dest/'v129.sh').write_text(script)
script=replace(script,'d16be47d49162bdb553ec3dca5787e28137716c8','f7b302312171ebcf0c524536d1a4fb4f65cb166b')
script=replace(script,'46eddb93cea036c954841a98bf782dd15b4fe821','fde7c31925582872d1ed3c9ecf77eca9b155b934')
script=replace(replace(script,',laplace_wim_media',''),',x86_laplace_wim.inc','')
script=replace(script,'PRIME_BUILD_JOBS=4 bash scripts/build_prime_tpm_dependencies.sh "$RUNNER_TEMP/tpm"','ln -s "$RUNNER_TEMP/../v129/tpm" "$RUNNER_TEMP/tpm"')
(dest/'v128.sh').write_text(script)
