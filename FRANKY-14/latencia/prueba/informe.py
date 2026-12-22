from pathlib import Path
import json
here=Path(__file__).resolve().parent
datos=json.loads((here/'resultados.json').read_bytes())
template=(here/'informe.tpl').read_text().replace('15.238 pasos sin recorrido confirmado','15.238 pasos confirmados sin recorrido')
import sys
Path(sys.argv[1]).write_text(template.replace('__PERFIL__',json.dumps(datos['perfil'],separators=(',',':'))))
