#!/usr/bin/env python3
"""Lee la evidencia de perfil.sh (una carpeta por variante) y dice dónde se fue el tiempo.

Uso: analizar.py CARPETA_DE_EVIDENCIA [variante ...]
"""
import json
import re
import sys
from collections import defaultdict
from pathlib import Path

# Orden importa: gana la primera regla que coincide. (categoría, patrón sobre "dso  símbolo")
RULES = [
    ('codigo traducido (el invitado ya en ARM64)', r'mundo-x-jit|\[JIT\]'),
    ('espera de turno y reparto entre hilos',
     r'run_threaded_smp|SmpWorkers|BusMutex|lane_wait|sched_yield|pthread_|futex|__aarch64_(ldadd|cas|swp|ldclr|ldset)'
     r'|std::mutex|condition_variable|__lll_|std::thread'),
    ('nucleo del anfitrion (planificador, llamadas)', r'^\[kernel'),
    ('traducir bloques (compilar)',
     r'ether_arm64::(decode|compile|Assembler|Emitter|translate|Block::|encode)|ether_arm64_compile|compile_ether|translate_ether'
     r'|decode_ether|\bassemble|mprotect|memfd|__clear_cache'),
    ('entrar y salir de cada bloque traducido',
     r'retire_ether_arm64_block|commit_ether_arm64_result|try_ether_arm64_block|ether_arm64_chain|ether_joint_pair_ready'
     r'|code_page_version|ether_arm64::Cache|retire_ether_decoded_block|materialize_ether_flags|ether_arm64|EtherBranch'
     r'|can_cache_translations|ResidentReadPages'),
    ('Laplace (leyes, series, ciclos, operadores)',
     r'[Ll]aplace|series|try_joint|scan_loop|counted_loop|evolution|zero_fill|zero_region|snapshot\(|causal|law_|_law|composer'
     r'|ci_mulsub|movntdq|projection|deduction|batch_candidate|run_shared_loop|grouped_loop|bounded_loop'),
    ('memoria del invitado (traducir direcciones, buscar paginas, copiar)',
     r'Cpu::translate|translate_instruction|find_page|segment_linear|MemoryFabric|EtherStateRam|ram_bus::|read_linear|write_linear'
     r'|bulk_memory_range|paging_policy|rule_at|EtherCoordinateField|write_ram_word|read_ram_word|resident_ram|page_table'
     r'|memcpy|memmove|memset|__memcpy|__memset|QuantumRam|qram|Qram'),
    ('interprete (instruccion por instruccion)',
     r'step_observed|Cpu::execute|Cpu::fetch|Cpu::modrm|Cpu::immediate|Cpu::step|little_endian_word|Cpu::szp|Cpu::extended'
     r'|Cpu::push|Cpu::pop|Cpu::read_operand|Cpu::write_operand|Cpu::arith|Cpu::alu|Cpu::sse|Cpu::x87|Cpu::string'
     r'|cosmic_pc::Cpu::'),
    ('placa y dispositivos (reloj, interrupciones, disco, video)',
     r'PcMotherboardC06|PcMachine|LocalApic|Nvme|Xhci|Hpet|Pit|Rtc|Gpu|gpu|Vga|UserNet|virtio|Qssd|qssd|AndroidBootSession'
     r'|clock_gettime|steady_clock|\[vdso\]'),
]
RULES = [(name, re.compile(pattern)) for name, pattern in RULES]
OTHER = 'otros (libc, libstdc++, sin clasificar)'

SELF = re.compile(r'^\s*([\d.]+)%\s+(\d+)\s+(\S.*?)\s+\[(.)\]\s+(.*)$')
INCL = re.compile(r'^\s*([\d.]+)%\s+([\d.]+)%\s+(\d+)\s+\[(.)\]\s+(.*)$')
DSO = re.compile(r'^\s*([\d.]+)%\s+(\d+)\s+(\S.*?)\s*$')


def funcname(symbol):
    """The function itself, without its argument list: parameter types must not decide the category."""
    handler = re.match(r'std::_Function_handler<[^,]*, (.*)', symbol)
    if handler:
        symbol = handler.group(1)
    return symbol.split('(')[0]


def category(dso, symbol):
    text = dso + '  ' + funcname(symbol)
    for name, pattern in RULES:
        if pattern.search(text):
            return name
    return OTHER


def short(symbol, width=86):
    symbol = funcname(symbol).replace('cosmic_pc::', '').replace('reverse_windows::', '')
    return symbol[:width]


def read_windows(folder):
    """-> list of dict(id, start, end, samples, by_symbol{(dso,sym):n}, by_dso{dso:n}, incl{sym:pct})"""
    spans = {}
    for line in (folder / 'ventanas.txt').read_text().split('\n'):
        parts = line.split()
        if len(parts) == 3:
            spans[parts[0]] = (float(parts[1]), float(parts[2]))
    windows = []
    for wid, (start, end) in sorted(spans.items()):
        w = dict(id=wid, start=start, end=end, by_symbol={}, by_dso={}, incl={}, samples=0)
        path = folder / 'ventanas' / f'{wid}-dso.txt'
        if not path.exists():
            continue
        for line in path.read_text(errors='replace').split('\n'):
            if line.startswith('#'):
                continue
            m = DSO.match(line)
            if m:
                w['by_dso'][m.group(3)] = int(m.group(2))
        w['samples'] = sum(w['by_dso'].values())
        for line in (folder / 'ventanas' / f'{wid}-propias.txt').read_text(errors='replace').split('\n'):
            m = SELF.match(line)
            if m and not line.startswith('#'):
                key = (m.group(3), m.group(5).strip())
                w['by_symbol'][key] = w['by_symbol'].get(key, 0) + int(m.group(2))
        for line in (folder / 'ventanas' / f'{wid}-inclusivas.txt').read_text(errors='replace').split('\n'):
            m = INCL.match(line)
            if m and not line.startswith('#'):
                sym = m.group(5).strip()
                w['incl'][sym] = max(w['incl'].get(sym, 0.0), float(m.group(1)))
        windows.append(w)
    return windows


def read_threads(folder):
    """-> {window id: cpu seconds used by all threads during the window}"""
    ticks = defaultdict(dict)
    for line in (folder / 'hilos.txt').read_text().split('\n'):
        parts = line.split()
        if len(parts) == 5:
            wid, edge, tid, utime, stime = parts
            ticks[(wid, edge)][tid] = int(utime) + int(stime)
    used, per_thread = {}, {}
    for (wid, edge), table in ticks.items():
        if edge != 'b':
            continue
        before = ticks.get((wid, 'a'), {})
        deltas = {tid: value - before.get(tid, 0) for tid, value in table.items()}
        used[wid] = sum(deltas.values()) / 100.0
        per_thread[wid] = sorted((v / 100.0 for v in deltas.values()), reverse=True)
    return used, per_thread


def read_progress(folder):
    """-> [(seconds, steps)] from the probe's own reports, plus events."""
    text = (folder / 'motor.log').read_text(errors='replace')
    points = [(int(s), int(p)) for s, p in re.findall(r'\[probe\] (\d+) s, (\d+) pasos', text)]
    found = re.search(r'encontrado ".*?" en (\d+) pasos, ([\d.]+) s', text)
    answer = re.search(r'respuesta ".*?" en (\d+) pasos, ([\d.]+) s despues', text)
    final = re.search(r'\[probe\] pasos (\d+) (\w+)', text)
    return points, found, answer, final


def steps_at(points, second):
    """Linear interpolation of the probe's 30 s reports."""
    if not points:
        return None
    before = [(s, p) for s, p in points if s <= second]
    after = [(s, p) for s, p in points if s > second]
    if not before:
        s, p = after[0]
        return p * second / s if s else None
    if not after:
        return before[-1][1]
    (s0, p0), (s1, p1) = before[-1], after[0]
    return p0 + (p1 - p0) * (second - s0) / (s1 - s0)


def get(d, path, default=None):
    for key in path.split('.'):
        if not isinstance(d, dict) or key not in d:
            return default
        d = d[key]
    return d


def analyze(folder, out=sys.stdout):
    p = lambda *a: print(*a, file=out)
    name = folder.name
    host = (folder / 'anfitrion.txt').read_text(errors='replace')
    p('=' * 100)
    p(f'VARIANTE {name}')
    for line in host.split('\n'):
        if re.match(r'(Model name|CPU\(s\)|nproc|PERFIL|variante|\[probe\])', line):
            p('  ' + line.strip())
    windows = read_windows(folder)
    used, per_thread = read_threads(folder)
    points, found, answer, final = read_progress(folder)
    diag = {}
    if (folder / 'diagnostic.json').exists():
        diag = json.loads((folder / 'diagnostic.json').read_text())

    total_seconds = windows[-1]['end'] if windows else 0
    total_steps = int(final.group(1)) if final else (points[-1][1] if points else 0)
    p(f'  duracion {total_seconds:.0f} s, pasos {total_steps:,}, '
      f'{total_steps / total_seconds / 1e6 if total_seconds else 0:.2f} M pasos/s')
    if found:
        p(f'  prompt: {float(found.group(2)):.0f} s, {int(found.group(1)):,} pasos')
    if answer:
        p(f'  validacion: {float(answer.group(2)):.0f} s despues del prompt, {int(answer.group(1)):,} pasos en total')

    # Phases: before the prompt, after the prompt.
    prompt_s = float(found.group(2)) if found else None

    def bucket(ws):
        cats, syms, samples, listed = defaultdict(int), defaultdict(int), 0, 0
        for w in ws:
            samples += w['samples']
            for (dso, sym), n in w['by_symbol'].items():
                cats[category(dso, sym)] += n
                syms[(dso, sym)] += n
                listed += n
        cats[OTHER] += samples - listed  # rows under the report's percent limit
        return cats, syms, samples

    phases = [('TODA LA CORRIDA', windows)]
    if prompt_s:
        phases.append(('ARRANQUE (hasta el prompt)', [w for w in windows if w['end'] <= prompt_s + 30]))
        phases.append(('TRABAJO (validacion, despues del prompt)', [w for w in windows if w['start'] >= prompt_s]))
    for title, ws in phases:
        if not ws:
            continue
        cats, syms, samples = bucket(ws)
        seconds = sum(w['end'] - w['start'] for w in ws)
        cpu = sum(used.get(w['id'], 0) for w in ws)
        s0, s1 = steps_at(points, ws[0]['start']), steps_at(points, ws[-1]['end'])
        p('-' * 100)
        p(f'{title}: {len(ws)} ventanas, {seconds:.0f} s de reloj, {cpu:.0f} s de procesador '
          f'({cpu / seconds if seconds else 0:.2f} procesadores ocupados), {samples:,} muestras')
        if s0 is not None and s1 is not None and seconds:
            p(f'  pasos del invitado: {s1 - s0:,.0f}  ->  {(s1 - s0) / seconds / 1e6:.2f} M pasos por segundo de reloj, '
              f'{(s1 - s0) / cpu / 1e6 if cpu else 0:.2f} M por segundo de procesador')
        p('  A donde va el tiempo de procesador:')
        for cat, n in sorted(cats.items(), key=lambda item: -item[1]):
            p(f'    {100 * n / samples if samples else 0:6.2f}%  {cat}')
        p('  Funciones con mas tiempo propio:')
        for (dso, sym), n in sorted(syms.items(), key=lambda item: -item[1])[:22]:
            p(f'    {100 * n / samples:6.2f}%  {short(sym)}   [{category(dso, sym)[:22]}]')

    # Inclusive view (who is responsible including callees), averaged over windows by samples.
    if windows:
        incl, weight = defaultdict(float), sum(w['samples'] for w in windows)
        for w in windows:
            for sym, pct in w['incl'].items():
                incl[sym] += pct * w['samples']
        p('-' * 100)
        p('Tiempo INCLUIDO lo que llaman (toda la corrida, las 40 mayores):')
        for sym, value in sorted(incl.items(), key=lambda item: -item[1])[:40]:
            p(f'    {value / weight:6.2f}%  {short(sym, 110)}')

    # Per-window series.
    p('-' * 100)
    p('Por ventana: [inicio s] procesadores ocupados | M pasos/s | % por categoria (traducido, turno, nucleo, bloques, Laplace, memoria, interprete, placa)')
    order = [RULES[i][0] for i in (0, 1, 2, 4, 5, 6, 7, 8)]
    for w in windows:
        cats, _, samples = bucket([w])
        seconds = w['end'] - w['start']
        s0, s1 = steps_at(points, w['start']), steps_at(points, w['end'])
        rate = (s1 - s0) / seconds / 1e6 if s0 is not None and s1 is not None and seconds else 0
        row = ' '.join(f'{100 * cats.get(c, 0) / samples if samples else 0:5.1f}' for c in order)
        p(f'  {w["id"]} [{w["start"]:6.0f}] {used.get(w["id"], 0) / seconds if seconds else 0:4.2f} | {rate:6.2f} | {row}')

    # The engine's own counters.
    if diag:
        p('-' * 100)
        p('Contadores del motor (diagnostic.json):')
        steps = get(diag, 'laplace.steps', {})
        phase = steps.get('phase', 0) or 1
        for key in ('translated', 'interpreted', 'law', 'cycle_closed_form', 'reuse', 'codec_fresh'):
            if key in steps:
                p(f'    pasos {key:18s} {steps[key]:>16,}  {100 * steps[key] / phase:6.2f}%')
        jit = diag.get('ether_jit_totals', {})
        if jit.get('executed_blocks'):
            p(f'    bloques ejecutados {jit["executed_blocks"]:,}; pasos por bloque {jit.get("guest_steps", 0) / jit["executed_blocks"]:.2f}; '
              f'bloques traducidos {jit.get("translated_blocks", 0):,} en {jit.get("native_compile_ns", 0) / 1e9:.1f} s; '
              f'pasos encadenados {jit.get("chain_steps", 0):,}; pasos del director {jit.get("director_steps", 0):,}')
            for key in ('cache_hits', 'code_version_hits', 'code_byte_checks', 'ram_read_callbacks', 'resident_read_hits',
                        'resident_read_misses', 'unsupported_block_fallbacks', 'data_fallbacks', 'invalidated',
                        'compiled_evictions', 'cache_trims', 'prefix_blocks', 'prefix_steps'):
                if key in jit:
                    p(f'      {key:28s} {jit[key]:>16,}')
        topo = diag.get('cpu_topology', {})
        for key in ('logical_processors', 'started', 'host_workers', 'host_workers_capacity', 'host_workers_peak_dispatch',
                    'threaded_dispatches', 'threaded_guest_steps', 'multi_worker_dispatches', 'multi_worker_guest_steps',
                    'coordinator_shared_bus_rounds', 'pause_yields', 'sampled_bus_grants', 'sampled_bus_contentions',
                    'sampled_bus_wait_ns', 'laplace_joint_attempts', 'laplace_joint_waves', 'laplace_joint_steps',
                    'laplace_joint_projected'):
            if key in topo:
                p(f'    {key:32s} {topo[key]:>16,}')
        lanes = topo.get('ram_lanes', {})
        if lanes:
            p('    carriles de RAM: ' + ', '.join(f'{k}={v:,}' if isinstance(v, int) else f'{k}={v}' for k, v in lanes.items()))
            if lanes.get('steps') is not None:
                p(f'      pasos en carril {100 * lanes["steps"] / phase:.2f}% de todos los pasos')
        clock = get(diag, 'hal_observed.work_clock', {})
        if clock:
            p(f'    reloj de trabajo: anfitrion {clock.get("host_ns", 0) / 1e9:.1f} s, concedido al invitado '
              f'{clock.get("granted_ns", 0) / 1e9:.1f} s, retenido {clock.get("withheld_ns", 0) / 1e9:.1f} s, '
              f'ocioso {clock.get("idle_ns", 0) / 1e9:.1f} s; {clock.get("steps_per_second", 0):,} pasos por segundo del invitado')
        waiting = get(diag, 'laplace.waiting', {})
        cycles = get(diag, 'laplace.cycles', {})
        if waiting or cycles:
            p(f'    ciclos de Laplace: pruebas {cycles.get("proofs", 0):,}, turnos cedidos {cycles.get("turns_handed_over", 0):,} '
              f'(total {waiting.get("turns_handed_over_total", 0):,}), saltos en forma cerrada {cycles.get("closed_form_answers", 0):,}, '
              f'procesadores detenidos {waiting.get("processors_halted", 0)} de {waiting.get("processors_started", 0)}')
        top = get(diag, 'interpreted_opcodes.top', [])
        if top:
            total = get(diag, 'interpreted_opcodes.steps', 0) or 1
            p('    opcodes que mas interpreta: ' + ', '.join(f'{item["opcode"]} {100 * item["steps"] / total:.1f}%' for item in top[:14]))
        governor = get(diag, 'cpu_topology.laplace_dispatch.governor.operators', {})
        if governor:
            p('    operadores de Laplace (intentos / aciertos / pasos):')
            for key, item in sorted(governor.items(), key=lambda kv: -kv[1].get('attempts', 0)):
                if item.get('attempts'):
                    p(f'      {key:14s} {item.get("attempts", 0):>14,} / {item.get("hits", 0):>14,} / {item.get("steps", 0):>16,}')
        timeline = diag.get('session_timeline', {})
        if timeline.get('points'):
            cols = timeline['columns']
            p('    linea de tiempo de la sesion: ' + ', '.join(cols[:6]))
            for point in timeline['points']:
                p('      ' + ' '.join(f'{v:>14,}' for v in point[:6]))
    return dict(name=name, seconds=total_seconds, steps=total_steps,
                prompt=(float(found.group(2)), int(found.group(1))) if found else None,
                answer=(float(answer.group(2)), int(answer.group(1))) if answer else None, points=points)


def main():
    root = Path(sys.argv[1])
    wanted = sys.argv[2:]
    folders = [f for f in sorted(root.iterdir()) if f.is_dir() and (f / 'ventanas.txt').exists()]
    if (root / 'ventanas.txt').exists():
        folders = [root]
    results = [analyze(f) for f in folders if not wanted or f.name in wanted or f.name.replace('perfil-', '') in wanted]
    if len(results) > 1:
        print('=' * 100)
        print('COMPARACION (mismo invitado, mismo trabajo)')
        print(f'  {"variante":28s} {"prompt s":>9s} {"pasos al prompt":>18s} {"validacion s":>13s} {"pasos totales":>18s} {"total s":>8s} {"M pasos/s":>10s}')
        for r in results:
            prompt = r['prompt'] or (0, 0)
            answer = r['answer'] or (0, 0)
            print(f'  {r["name"]:28s} {prompt[0]:9.0f} {prompt[1]:18,} {answer[0]:13.0f} {answer[1] or r["steps"]:18,} '
                  f'{r["seconds"]:8.0f} {r["steps"] / r["seconds"] / 1e6 if r["seconds"] else 0:10.2f}')
        # Time each variant needed to reach the same number of guest steps.
        marks = [1e9, 2e9, 3e9, 4e9, 5e9, 6e9, 8e9, 10e9]
        print('  segundos hasta N mil millones de pasos: ' + ' '.join(f'{m / 1e9:>6.0f}' for m in marks))
        for r in results:
            row = []
            for mark in marks:
                hit = next((s for s, steps in r['points'] if steps >= mark), None)
                row.append(f'{hit:6d}' if hit is not None else '     -')
            print(f'  {r["name"]:38s} ' + ' '.join(row))


if __name__ == '__main__':
    main()
