# enciende.py geany.conf complemento.so : lo suma a los complementos encendidos sin tocar lo demas. Si no hay archivo, lo crea.
import os, re, sys
conf, so = sys.argv[1:3]; t = open(conf).read() if os.path.exists(conf) else ''
if '[plugins]' not in t: t = t.rstrip('\n') + ('\n\n' if t.strip() else '') + '[plugins]\n'
i = t.index('[plugins]') + len('[plugins]'); j = t.find('\n[', i); j = len(t) if j < 0 else j; s = t[i:j]
s = re.sub(r'(?m)^load_plugins=.*$', 'load_plugins=true', s) if re.search(r'(?m)^load_plugins=', s) else '\nload_plugins=true' + s
m = re.search(r'(?m)^active_plugins=(.*)$', s)
if not m: s = f'\nactive_plugins={so};' + s
elif so not in m[1]: s = s[:m.start(1)] + (m[1].rstrip(';') + ';' if m[1].strip(';') else '') + so + ';' + s[m.end(1):]
os.makedirs(os.path.dirname(conf) or '.', exist_ok=True); open(conf, 'w').write(t[:i] + s + t[j:])
