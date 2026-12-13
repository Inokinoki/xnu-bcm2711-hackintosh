#!/usr/bin/env python3
"""Dump what every vCPU of a running QEMU is doing, through its HMP monitor socket.

  qemu-cpu-dump.py MONITOR_SOCKET KERNEL [WORDS...]

For each CPU: PC, LR, SP, exception level and DAIF, and a frame-pointer backtrace
(x29 chain), symbolized with the kernel's Mach-O symbol table (tools/macho_sym.py).
WORDS are extra kernel symbols (or symbol+offset) whose 64-bit value is printed;
the word cpu_signal prints each CPU's cpu_data->cpu_signal (bit 31 = SIGPdisabled:
that CPU takes no IPIs and never idles in WFI).
No gdb needed (Homebrew's QEMU on the macOS runners has none to pair with).
For a hung boot: pi4-qemu-boot.sh runs this when the console stops (HANG_SECS).
"""
import bisect, os, re, socket, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import macho_sym  # noqa: E402


class Monitor:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)
        self.s.settimeout(5)
        self.read()

    def read(self):
        buf = b''
        while not buf.endswith(b'(qemu) '):
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                break
            if not d:
                break
            buf += d
        return buf.decode(errors='replace')

    def cmd(self, c):
        self.s.sendall((c + '\n').encode())
        out = self.read()
        out = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', out).replace('\r', '')
        lines = out.split('\n')
        # drop the echoed command and the prompt
        return '\n'.join(l for l in lines if l.strip() and not l.startswith('(qemu)') and l.strip() != c)


def regs(text):
    r = {}
    for m in re.finditer(r'\b(PC|SP|X\d\d|PSTATE)=([0-9a-f]+)', text):
        r[m.group(1)] = int(m.group(2), 16)
    m = re.search(r'PSTATE=[0-9a-f]+ .*?EL(\d)([th])', text)
    if m:
        r['EL'] = m.group(1) + m.group(2)
    return r


def main():
    mon = Monitor(sys.argv[1])
    syms = macho_sym.load(sys.argv[2])
    keys = [v for v, _ in syms]
    names = {n: v for v, n in syms}

    def sym(a):
        i = bisect.bisect_right(keys, a) - 1
        if i < 0 or a - syms[i][0] > 0x100000:
            return hex(a)
        return '%#x %s+%#x' % (a, syms[i][1], a - syms[i][0])

    def q(addr):
        out = mon.cmd('x /1gx %#x' % addr)
        m = re.search(r':\s*0x([0-9a-f]+)', out)
        return int(m.group(1), 16) if m else None

    ncpu = len(re.findall(r'CPU #\d+', mon.cmd('info cpus')))
    for n in range(ncpu):
        mon.cmd('cpu %d' % n)
        r = regs(mon.cmd('info registers'))
        if 'PC' not in r:
            print('cpu %d: no registers' % n)
            continue
        ps = r.get('PSTATE', 0)
        print('cpu %d: EL%s DAIF=%x PC %s' % (n, r.get('EL', '?'), (ps >> 6) & 0xf, sym(r['PC'])))
        print('        LR %s  SP %#x' % (sym(r.get('X30', 0)), r.get('SP', 0)))
        fp = r.get('X29', 0)
        for _ in range(24):
            if fp < 0xfffffff000000000 or fp & 7:
                break
            nfp, lr = q(fp), q(fp + 8)
            if nfp is None or lr is None or lr == 0:
                break
            print('        <- %s' % sym(lr))
            if nfp <= fp:
                break
            fp = nfp
    if len(sys.argv) > 3:
        mon.cmd('cpu 0')
        for w in sys.argv[3:]:
            if w == 'cpu_signal':
                # CpuDataEntries[i] = {cpu_data_paddr, cpu_data_vaddr}; cpu_signal is at 0x48
                ents = names.get('_CpuDataEntries')
                for i in range(ncpu if ents is not None else 0):
                    cd = q(ents + 16 * i + 8)
                    v = q(cd + 0x48) if cd else None
                    print('cpu_signal[%d] = %s' % (i, '%#x' % (v & 0xffffffff) if v is not None else '?'))
                if ents is None:
                    print('cpu_signal: no CpuDataEntries symbol')
                continue
            base, _, off = w.partition('+')
            a = names.get(base) or names.get('_' + base)
            if a is None:
                print('%s: no symbol' % w)
                continue
            a += int(off, 0) if off else 0
            v = q(a)
            print('%s @%#x = %s' % (w, a, hex(v) if v is not None else '?'))


if __name__ == '__main__':
    main()
