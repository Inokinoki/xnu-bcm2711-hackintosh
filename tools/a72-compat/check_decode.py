#!/usr/bin/env python3
"""Compare a72_emulate()'s verdicts (difftest ROUNDS FILE) with LLVM's disassembly of the same words."""
import re, subprocess, sys

EMULATED = re.compile(r"""^(
    (pac|aut)(ia|ib|da|db)|(pac|aut)(iza|izb|dza|dzb)|xpac[id]|pacga|reta[ab]|b(l)?ra[ab]z?|ldra[ab]|
    (ld|st)(add|clr|eor|set|smax|smin|umax|umin)(a|l|al)?[bh]?|swp(a|l|al)?[bh]?|cas(a|l|al)?[bh]?|casp(a|l|al)?|
    ldapr[bh]?|ldapur(s?[bh]|sw)?|stlur[bh]?|
    rmif|setf(8|16)|cfinv|xaflag|axflag|sb|
    aes(e|d|mc|imc)|sha1(c|p|m|h|su0|su1)|sha256(h|h2|su0|su1)|sha512(h|h2|su0|su1)|eor3|bcax|xar|rax1
)$""", re.X)
SYSTEM = re.compile(r"^(msr (dit|ssbs),|mrs \w+, (dit|ssbs|cntvctss_el0)$)", re.I)

words = [line.split() for line in open(sys.argv[1])]
text = "\n".join(" ".join(f"0x{b:02x}" for b in bytes.fromhex(w)[::-1]) for w, _ in words)
out = subprocess.run(["llvm-mc", "--disassemble", "--triple=aarch64", "--mattr=+all", "--show-encoding"],
                     input=text, capture_output=True, text=True).stdout
known = {}
for line in out.splitlines():
    m = re.match(r"\s+(.*?)\s*// encoding: \[(.*?)\]", line)
    if m:
        known[bytes(int(b, 16) for b in m[2].split(","))[::-1].hex()] = re.sub(r"\s+", " ", m[1])
wrong = claimed = 0
for w, verdict in words:
    asm = known.get(w, "<undefined>")
    name = asm.split(" ")[0]
    if re.match(r"(stlur|ldapur) [bhsdq]\d", asm):
        name = "FEAT_LRCPC3"  # ARMv8.9 SIMD forms, not emulated
    want = bool(EMULATED.match(name) or SYSTEM.match(asm) or (name in ("pmull", "pmull2") and ".1q" in asm))
    claimed += verdict == "1"
    if want != (verdict == "1"):
        wrong += 1
        if wrong <= 15:
            print(f"  {w} {asm}: emulator says {'yes' if verdict == '1' else 'no'}")
print(f"{len(words)} words, {claimed} emulated, {len(known)} known to LLVM, {wrong} disagreements")
ok = not wrong and claimed and known
print("DECODE PASS" if ok else "DECODE FAIL")
sys.exit(not ok)
