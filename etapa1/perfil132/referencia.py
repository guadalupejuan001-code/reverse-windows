#!/usr/bin/env python3
"""El mismo Ubuntu en un emulador de referencia: QEMU con TCG (sin virtualización, todo traducido).

Arranca el kernel y el initrd de la ISO hasta el prompt, lanza el mismo trabajo que la sonda
(trabajo-portable.txt) y mide segundos de reloj y de procesador. Sirve de regla: cuánto tarda
este invitado en esta máquina con un motor x86 maduro.

Uso: referencia.py ISO SALIDA PROCESADORES multi|single [RAM]
"""
import os
import resource
import select
import subprocess
import sys
import time
from pathlib import Path

PROMPT = b'root@mundo-x:'
DONE = b'FIN-42'
LIMIT = 1500.0


def run(iso, out, smp, thread, ram, job):
    work = out / 'trabajo'
    work.mkdir(parents=True, exist_ok=True)
    subprocess.run(['xorriso', '-osirrox', 'on', '-indev', iso,
                    '-extract', '/EFI/BOOT/BOOTX64.EFI', str(work / 'vmlinuz'),
                    '-extract', '/initrd', str(work / 'initrd')],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    disk = work / 'disco.img'
    with open(disk, 'wb') as handle:
        handle.truncate(2_000_000_000_000)  # the board's disk size; sparse
    command = [
        'qemu-system-x86_64', '-machine', 'q35,memory-backend=ram', '-m', ram,
        '-object', f'memory-backend-ram,id=ram,size={ram},reserve=off',
        '-accel', f'tcg,thread={thread}', '-cpu', 'max', '-smp', str(smp),
        '-kernel', str(work / 'vmlinuz'), '-initrd', str(work / 'initrd'),
        '-append', 'quiet console=ttyS0,115200 txfresh',
        # As on the board: the ISO is a USB stick on xHCI, the disk is NVMe, the network is user NAT.
        '-drive', f'file={iso},if=none,id=cd,format=raw,readonly=on', '-device', 'qemu-xhci',
        '-device', 'usb-storage,drive=cd',
        '-drive', f'file={disk},if=none,id=nv,format=raw', '-device', 'nvme,drive=nv,serial=tx1',
        '-netdev', 'user,id=n0', '-device', 'virtio-net-pci,netdev=n0',
        '-display', 'none', '-monitor', 'none', '-serial', 'stdio', '-no-reboot',
    ]
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.monotonic()
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=open(out / 'qemu-errores.txt', 'wb'))
    os.set_blocking(process.stdout.fileno(), False)
    seen = bytearray()
    prompt_at = done_at = None
    answer_from = 0
    with open(out / 'serie.log', 'wb') as log:
        while time.monotonic() - start < LIMIT:
            if process.poll() is not None:
                break
            ready, _, _ = select.select([process.stdout], [], [], 0.2)
            if not ready:
                continue
            chunk = process.stdout.read(65536)
            if not chunk:
                continue
            log.write(chunk)
            log.flush()
            seen += chunk
            now = time.monotonic() - start
            if prompt_at is None and PROMPT in seen:
                prompt_at = now
                answer_from = len(seen)
                process.stdin.write(job.encode() + b'\r')
                process.stdin.flush()
            if prompt_at is not None and seen.find(DONE, answer_from) >= 0:
                done_at = now
                break
    alive = process.poll() is None
    if alive:
        process.terminate()
    process.wait()
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = (after.ru_utime + after.ru_stime) - (before.ru_utime + before.ru_stime)
    text = bytes(seen).replace(b'\r', b'')
    tail = text.split(b'\n')[-60:]
    (out / 'serie-final.txt').write_bytes(b'\n'.join(tail) + b'\n')
    return dict(prompt=prompt_at, done=done_at, cpu=cpu, alive=alive, exit=process.returncode,
                job_ok=b'TRABAJO-2' in text[answer_from:] and b'5999999' in text[answer_from:])


def main():
    iso, out, smp, thread = sys.argv[1], Path(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
    ram = sys.argv[5] if len(sys.argv) > 5 else '64G'
    out.mkdir(parents=True, exist_ok=True)
    job = (Path(__file__).resolve().parent / 'trabajo-portable.txt').read_text().strip()
    version = subprocess.run(['qemu-system-x86_64', '--version'], capture_output=True, text=True).stdout.split('\n')[0]
    result = run(iso, out, smp, thread, ram, job)
    if result['prompt'] is None and not result['alive'] and ram != '8G':
        # A host that refuses the guest's full RAM size: the same boot with less RAM, said in the result.
        ram = '8G'
        result = run(iso, out, smp, thread, ram, job)
    f = lambda value: 'no' if value is None else f'{value:.1f}'
    work = None if result['prompt'] is None or result['done'] is None else result['done'] - result['prompt']
    line = (f'REFERENCIA procesadores={smp} hilos={thread} ram={ram} prompt_s={f(result["prompt"])} '
            f'trabajo_s={f(work)} total_s={f(result["done"])} cpu_s={result["cpu"]:.1f} '
            f'trabajo_ok={int(result["job_ok"])} | {version}')
    print(line)
    (out / 'referencia.txt').write_text(line + '\n')
    return 0 if result['done'] is not None and result['job_ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
