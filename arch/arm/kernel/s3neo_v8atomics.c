/*
 * S3NEO: emulate ARMv8 AArch32 load-acquire/store-release and CRC32 instructions.
 *
 * Safety net for userspace built for ARMv8 (Android 11 of a Cortex-A53 phone). The hot paths are
 * rewritten ahead of time (tools_scripts/v8to7); what that misses traps here: slow but correct.
 *
 * The exclusive monitor does not survive an exception return, so LDAEX records address and value in
 * the thread and STLEX is a compare-and-exchange against that value.
 */
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/hash.h>
#include <linux/uaccess.h>
#include <asm/traps.h>
#include <asm/ptrace.h>

static unsigned long s3neo_v8atomics_count;
module_param_named(count, s3neo_v8atomics_count, ulong, 0444);

struct v8op {
	unsigned int load, ex, size, rn, rt, rt2, rd;	/* size: log2 bytes */
};

static int cond_ok(unsigned int cond, unsigned long psr)
{
	int n = (psr >> 31) & 1, z = (psr >> 30) & 1, c = (psr >> 29) & 1, v = (psr >> 28) & 1, r;

	switch (cond >> 1) {
	case 0: r = z; break;
	case 1: r = c; break;
	case 2: r = n; break;
	case 3: r = v; break;
	case 4: r = c && !z; break;
	case 5: r = n == v; break;
	case 6: r = !z && n == v; break;
	default: return 1;
	}
	return (cond & 1) ? !r : r;
}

/* advance PC and the Thumb IT state; returns whether the instruction's condition holds */
static int step(struct pt_regs *regs, unsigned int instr, int *exec)
{
	unsigned long psr = regs->ARM_cpsr;
	unsigned int cond = 0xe, it;

	if (thumb_mode(regs)) {
		it = ((psr >> 8) & 0xfc) | ((psr >> 25) & 3);
		if (it & 0xf) {
			cond = it >> 4;
			it = (it & 7) ? ((it & 0xe0) | ((it << 1) & 0x1f)) : 0;
			regs->ARM_cpsr = (psr & ~0x0600fc00UL) | ((it & 0xfc) << 8) | ((it & 3) << 25);
		}
	} else {
		cond = instr >> 28;
	}
	*exec = cond_ok(cond, psr);
	regs->ARM_pc += 4;
	return 0;
}

#define UEX(insn_ld, insn_st, cmp, old, new, addr, res, tmp, err)			\
	__asm__ __volatile__(								\
	"	mov	%0, #1\n"							\
	"1:	" insn_ld "\n"								\
	"	" cmp "\n"								\
	"	bne	3f\n"								\
	"2:	" insn_st "\n"								\
	"	teq	%0, #0\n"							\
	"	bne	1b\n"								\
	"3:\n"										\
	"	.pushsection .fixup,\"ax\"\n"						\
	"	.align	2\n"								\
	"4:	mov	%1, #-14\n"	/* -EFAULT */				\
	"	b	3b\n"								\
	"	.popsection\n"								\
	"	.pushsection __ex_table,\"a\"\n"					\
	"	.align	3\n"								\
	"	.long	1b, 4b, 2b, 4b\n"						\
	"	.popsection"								\
	: "=&r" (res), "+r" (err), "=&r" (tmp)						\
	: "r" (addr), "r" (old), "r" (new)						\
	: "cc", "memory")

static int ucmpxchg(unsigned long addr, unsigned int size, u64 old, u64 new, int *failed)
{
	unsigned int res, t, o = old, n = new;
	int err = 0;
	u64 t64;

	switch (size) {
	case 0: UEX("ldrexb %2, [%3]", "strexb %0, %5, [%3]", "teq %2, %4", o, n, addr, res, t, err); break;
	case 1: UEX("ldrexh %2, [%3]", "strexh %0, %5, [%3]", "teq %2, %4", o, n, addr, res, t, err); break;
	case 2: UEX("ldrex %2, [%3]", "strex %0, %5, [%3]", "teq %2, %4", o, n, addr, res, t, err); break;
	default:
		UEX("ldrexd %2, %H2, [%3]", "strexd %0, %5, %H5, [%3]",
		    "teq %2, %4\n	teqeq %H2, %H4", old, new, addr, res, t64, err);
	}
	*failed = res;
	return err;
}

static int uload(unsigned long addr, unsigned int size, u64 *val)
{
	u8 b; u16 h; u32 w; u64 d = 0;
	int err = 0;

	switch (size) {
	case 0: err = get_user(b, (u8 __user *) addr); *val = b; break;
	case 1: err = get_user(h, (u16 __user *) addr); *val = h; break;
	case 2: err = get_user(w, (u32 __user *) addr); *val = w; break;
	default:
		__asm__ __volatile__(
		"1:	ldrexd	%1, %H1, [%2]\n"
		"2:\n"
		"	.pushsection .fixup,\"ax\"\n"
		"	.align	2\n"
		"3:	mov	%0, #-14\n"
		"	b	2b\n"
		"	.popsection\n"
		"	.pushsection __ex_table,\"a\"\n"
		"	.align	3\n"
		"	.long	1b, 3b\n"
		"	.popsection"
		: "+r" (err), "+r" (d) : "r" (addr) : "cc");
		*val = d;
	}
	return err;
}

static void note(struct pt_regs *regs, unsigned long pc)
{
	static unsigned long seen[256];
	unsigned long *s = &seen[hash_long(pc, 8)];

	s3neo_v8atomics_count++;
	if (*s != pc) {
		*s = pc;
		if (printk_ratelimit())
			pr_info("S3NEO v8emu: %s (%d) pc=%08lx\n", current->comm, task_pid_nr(current), pc);
	}
}

static int do_atomic(struct pt_regs *regs, unsigned int instr, const struct v8op *d)
{
	struct thread_struct *th = &current->thread;
	unsigned long addr = regs->uregs[d->rn], pc = regs->ARM_pc;
	unsigned int bytes = 1 << d->size;
	int exec, failed = 1, err = 0;
	u64 v;

	if (addr & (bytes - 1))
		return 1;
	note(regs, pc);
	if (!access_ok(VERIFY_WRITE, addr, bytes))
		goto segv;
	step(regs, instr, &exec);
	if (!exec)
		return 0;

	if (d->load) {
		err = uload(addr, d->size, &v);
		smp_mb();
		if (err)
			goto fault;
		regs->uregs[d->rt] = (u32) v;
		if (d->size == 3)
			regs->uregs[d->rt2] = (u32) (v >> 32);
		if (d->ex) {
			th->s3neo_ex_addr = addr;
			th->s3neo_ex_val = v;
			th->s3neo_ex_size = bytes;
		}
		return 0;
	}

	v = regs->uregs[d->rt];
	if (d->size == 3)
		v |= (u64) regs->uregs[d->rt2] << 32;
	else if (d->size < 2)
		v &= (1u << (8 * bytes)) - 1;
	smp_mb();
	if (d->ex) {
		if (th->s3neo_ex_size == bytes && th->s3neo_ex_addr == addr)
			err = ucmpxchg(addr, d->size, th->s3neo_ex_val, v, &failed);
		th->s3neo_ex_size = 0;
		if (err)
			goto fault;
		regs->uregs[d->rd] = failed;
	} else {
		switch (d->size) {
		case 0: err = put_user((u8) v, (u8 __user *) addr); break;
		case 1: err = put_user((u16) v, (u16 __user *) addr); break;
		default: err = put_user((u32) v, (u32 __user *) addr); break;
		}
		if (err)
			goto fault;
	}
	smp_mb();
	return 0;

fault:
	regs->ARM_pc = pc;
segv:
	{
		siginfo_t info = { .si_signo = SIGSEGV, .si_code = SEGV_MAPERR, .si_addr = (void __user *) addr };

		current->thread.address = addr;
		force_sig_info(SIGSEGV, &info, current);
	}
	return 0;
}

static int t32_atomic(struct pt_regs *regs, unsigned int i)
{
	struct v8op d = {
		.load = (i >> 20) & 1, .rn = (i >> 16) & 15, .rt = (i >> 12) & 15, .rt2 = (i >> 8) & 15,
		.ex = (i >> 6) & 1, .size = (i >> 4) & 3, .rd = i & 15,
	};

	if ((!d.ex && d.size == 3) || d.rn == 15 || d.rt == 15 || (d.size == 3 && d.rt2 == 15) ||
	    (!d.load && d.ex && d.rd == 15))
		return 1;
	return do_atomic(regs, i, &d);
}

static int a32_atomic(struct pt_regs *regs, unsigned int i)
{
	static const unsigned char sz[4] = { 2, 3, 0, 1 };
	struct v8op d = {
		.load = (i >> 20) & 1, .rn = (i >> 16) & 15, .ex = (i >> 9) & 1, .size = sz[(i >> 21) & 3],
	};

	if ((i >> 28) == 15 || ((i >> 8) & 1))		/* bit 8 set: ARMv7 LDREX/STREX */
		return 1;
	if (d.load) {
		d.rt = (i >> 12) & 15;
	} else {
		d.rt = i & 15;
		d.rd = (i >> 12) & 15;
	}
	d.rt2 = d.rt + 1;
	if ((!d.ex && d.size == 3) || d.rn == 15 || d.rt == 15 || (d.size == 3 && (d.rt & 1)) ||
	    (!d.load && d.ex && d.rd == 15))
		return 1;
	return do_atomic(regs, i, &d);
}

static u32 crc_step(u32 crc, u32 v, int bytes, int c)
{
	int i;

	if (bytes < 4)
		v &= (1u << (8 * bytes)) - 1;
	crc ^= v;
	for (i = 0; i < 8 * bytes; i++)
		crc = (crc >> 1) ^ ((crc & 1) ? (c ? 0x82f63b78 : 0xedb88320) : 0);
	return crc;
}

static int do_crc(struct pt_regs *regs, unsigned int i, int c, int sz, int rd)
{
	int rn = (i >> 16) & 15, rm = i & 15, exec;

	if (sz == 3 || rn == 15 || rm == 15 || rd == 15)
		return 1;
	note(regs, regs->ARM_pc);
	step(regs, i, &exec);
	if (exec)
		regs->uregs[rd] = crc_step(regs->uregs[rn], regs->uregs[rm], 1 << sz, c);
	return 0;
}

static int t32_crc(struct pt_regs *regs, unsigned int i)
{
	return do_crc(regs, i, (i >> 20) & 1, (i >> 4) & 3, (i >> 8) & 15);
}

static int a32_crc(struct pt_regs *regs, unsigned int i)
{
	return (i >> 28) == 15 ? 1 : do_crc(regs, i, (i >> 9) & 1, (i >> 21) & 3, (i >> 12) & 15);
}

#define HOOK(m, v, t, f) { .instr_mask = m, .instr_val = v, .cpsr_mask = MODE_MASK | PSR_T_BIT,	\
			   .cpsr_val = USR_MODE | (t), .fn = f }
static struct undef_hook hooks[] = {
	HOOK(0xffe00080, 0xe8c00080, PSR_T_BIT, t32_atomic),
	HOOK(0x0f800cf0, 0x01800c90, 0, a32_atomic),
	HOOK(0xffe0f0c0, 0xfac0f080, PSR_T_BIT, t32_crc),
	HOOK(0x0f900df0, 0x01000040, 0, a32_crc),
};

static int __init s3neo_v8atomics_init(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(hooks); i++)
		register_undef_hook(&hooks[i]);
	pr_info("S3NEO: ARMv8 acquire/release + CRC32 emulation registered\n");
	return 0;
}
late_initcall(s3neo_v8atomics_init);
