# Rebuilt from the session record (threads.md section 12.9): writes the two variants of 5.2.
#   syscall-b.c  option b: syscall_pid reads procs[running_task[pid]]; the host can set it with set_task
#   host-a.mjs   option a: the trampoline imports its pid as a mutable global
# The replacements are the ones that ran on 2026-12-01, unchanged; only the paths became arguments.
# Usage: python3 mkvariants.py SYSCALL_C HOST_MJS OUTDIR
#   (inputs as of main b46a945: git show b46a945:kernel/syscall.c, git show b46a945:boot/host.mjs)
import sys
src_k, src_h, S = sys.argv[1], sys.argv[2], sys.argv[3]
# variant b: the kernel looks up the running task of the process on every call
k=open(src_k).read()
old="  struct proc *p = &procs[pid]; /* a local, so the cases below need not reload cur */"
assert old in k
k=k.replace(old,"  struct proc *p = &procs[running_task[pid]]; /* prototype (b): the host names the running task */")
k=k.replace("EXPORT(syscall_pid) long syscall_pid","unsigned char running_task[NPROC] = {\n#define R4(n) n, n + 1, n + 2, n + 3\n#define R16(n) R4(n), R4(n + 4), R4(n + 8), R4(n + 12)\n  R16(0), R16(16), R16(32), R16(48)\n};\nEXPORT(set_task) void set_task(int pid, int tid) { running_task[pid] = tid; }\nEXPORT(syscall_pid) long syscall_pid",1)
open(S+'/syscall-b.c','w').write(k)
# variant a: the trampoline's pid global is mutable
h=open(src_h).read()
old="0x01, 0x70, 0x03, 0x70, 0x69, 0x64, 0x03, 0x7f, 0x00,"
assert old in h
h=h.replace(old,"0x01, 0x70, 0x03, 0x70, 0x69, 0x64, 0x03, 0x7f, 0x01,")
n=h.count("p: { pid } }") + h.count("p: { pid: cpid } }")
h=h.replace("p: { pid } }","p: { pid: new WebAssembly.Global({ value: 'i32', mutable: true }, pid) } }").replace("p: { pid: cpid } }","p: { pid: new WebAssembly.Global({ value: 'i32', mutable: true }, cpid) } }")
print('trampoline instantiations patched:', n)
open(S+'/host-a.mjs','w').write(h)
