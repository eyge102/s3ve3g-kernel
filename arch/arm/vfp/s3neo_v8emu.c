/*
 * S3NEO: emulate the ARMv8 AArch32 VFP instructions Cortex-A7 lacks.
 *
 * The ported Samsung firmware was built for Cortex-A53 (32-bit userspace); many
 * of its libraries use VSEL, VMAXNM/VMINNM, VRINT{A,N,P,M,R,X,Z} and
 * VCVT{A,N,P,M}, which raise SIGILL on this ARMv7 CPU (e.g. face detection in
 * libFacePreProcessing). They are pure functions of register values, so they
 * are emulated with integer arithmetic on the IEEE-754 bit patterns: the
 * thread's VFP state is synced to memory, modified and reloaded on next use.
 *
 * Floating point exception flags are not updated.
 */
#ifndef S3NEO_HOST_TEST
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/preempt.h>
#include <asm/traps.h>
#include <asm/ptrace.h>
#include <asm/thread_info.h>
#include <asm/vfp.h>
#endif

enum { RM_N = 0, RM_P = 1, RM_M = 2, RM_Z = 3, RM_A = 4 };

struct fmt {
	int mbits, ebits, bias;
};
static const struct fmt F32 = { 23, 8, 127 }, F64 = { 52, 11, 1023 };

#define BIT64(n) ((unsigned long long) 1 << (n))

static int fp_isnan(unsigned long long x, const struct fmt *f)
{
	unsigned long long e = (x >> f->mbits) & (BIT64(f->ebits) - 1);

	return e == BIT64(f->ebits) - 1 && (x & (BIT64(f->mbits) - 1));
}

static int fp_issnan(unsigned long long x, const struct fmt *f)
{
	return fp_isnan(x, f) && !(x & BIT64(f->mbits - 1));
}

static unsigned long long fp_quiet(unsigned long long x, const struct fmt *f)
{
	return x | BIT64(f->mbits - 1);
}

/* round to an integral value in floating point format */
static unsigned long long fp_rint(unsigned long long x, const struct fmt *f, int rm)
{
	int sbit = f->mbits + f->ebits;
	unsigned long long sign = (x >> sbit) & 1, signbit = sign << sbit;
	unsigned long long mant = x & (BIT64(f->mbits) - 1);
	int exp = (int) ((x >> f->mbits) & (BIT64(f->ebits) - 1));
	int e = exp - f->bias, inc = 0;

	if (exp == (int) (BIT64(f->ebits) - 1))
		return mant ? fp_quiet(x, f) : x;	/* NaN / infinity */
	if (e >= f->mbits)
		return x;				/* already integral */
	if (e < 0) {					/* |x| < 1 */
		if (!(x & ~signbit))
			return x;			/* +-0 */
		switch (rm) {
		case RM_N: inc = e == -1 && mant; break;
		case RM_A: inc = e == -1; break;
		case RM_P: inc = !sign; break;
		case RM_M: inc = sign; break;
		}
		return signbit | (inc ? (unsigned long long) f->bias << f->mbits : 0);
	} else {
		int fb = f->mbits - e;
		unsigned long long mask = BIT64(fb) - 1, r = x & mask;
		unsigned long long half = BIT64(fb - 1);
		int lsb = fb == f->mbits ? 1 : (int) ((x >> fb) & 1);

		if (!r)
			return x;
		switch (rm) {
		case RM_N: inc = r > half || (r == half && lsb); break;
		case RM_A: inc = r >= half; break;
		case RM_P: inc = !sign; break;
		case RM_M: inc = sign; break;
		}
		x &= ~mask;
		return inc ? x + BIT64(fb) : x;
	}
}

/* convert to a 32-bit integer with rounding mode rm, saturating */
static unsigned int fp_cvt(unsigned long long x, const struct fmt *f, int rm, int is_signed)
{
	unsigned long long y, m, mag;
	int sign, exp, e;

	if (fp_isnan(x, f))
		return 0;
	y = fp_rint(x, f, rm);
	sign = (int) ((y >> (f->mbits + f->ebits)) & 1);
	exp = (int) ((y >> f->mbits) & (BIT64(f->ebits) - 1));
	m = y & (BIT64(f->mbits) - 1);
	if (!exp && !m)
		return 0;
	e = exp - f->bias;
	if (e > 32 || exp == (int) (BIT64(f->ebits) - 1)) {
		mag = BIT64(33);			/* saturates below */
	} else {
		m |= BIT64(f->mbits);
		mag = e >= f->mbits ? m << (e - f->mbits) : m >> (f->mbits - e);
	}
	if (is_signed) {
		if (!sign)
			return mag > 0x7fffffffULL ? 0x7fffffffU : (unsigned int) mag;
		return mag > 0x80000000ULL ? 0x80000000U : (unsigned int) -(long long) mag;
	}
	if (sign)
		return 0;
	return mag > 0xffffffffULL ? 0xffffffffU : (unsigned int) mag;
}

/* total order key: larger key = larger value (-0 < +0) */
static unsigned long long fp_key(unsigned long long x, const struct fmt *f)
{
	unsigned long long sbit = BIT64(f->mbits + f->ebits);
	unsigned long long all = sbit | (sbit - 1);

	return (x & sbit) ? (~x & all) : (x | sbit);
}

static unsigned long long fp_maxminnm(unsigned long long a, unsigned long long b,
				      const struct fmt *f, int is_min)
{
	int an = fp_isnan(a, f), bn = fp_isnan(b, f);

	if (fp_issnan(a, f))
		return fp_quiet(a, f);
	if (fp_issnan(b, f))
		return fp_quiet(b, f);
	if (an && bn)
		return a;
	if (an)
		return b;
	if (bn)
		return a;
	if (is_min)
		return fp_key(a, f) <= fp_key(b, f) ? a : b;
	return fp_key(a, f) >= fp_key(b, f) ? a : b;
}

/* NZCV condition check, cond = ARM condition code */
static int cond_pass(unsigned int cond, unsigned long psr)
{
	int n = (psr >> 31) & 1, z = (psr >> 30) & 1, c = (psr >> 29) & 1, v = (psr >> 28) & 1;
	int r;

	switch (cond >> 1) {
	case 0: r = z; break;
	case 1: r = c; break;
	case 2: r = n; break;
	case 3: r = v; break;
	case 4: r = c && !z; break;
	case 5: r = n == v; break;
	case 6: r = !z && n == v; break;
	default: return 1;			/* AL */
	}
	return (cond & 1) ? !r : r;
}

#ifndef S3NEO_HOST_TEST

static unsigned long long get_reg(struct vfp_hard_struct *h, int dbl, int n)
{
	if (dbl)
		return h->fpregs[n];
	return (h->fpregs[n >> 1] >> ((n & 1) * 32)) & 0xffffffffULL;
}

static void put_reg(struct vfp_hard_struct *h, int dbl, int n, unsigned long long v)
{
	if (dbl) {
		h->fpregs[n] = v;
	} else {
		int sh = (n & 1) * 32;

		h->fpregs[n >> 1] = (h->fpregs[n >> 1] & ~(0xffffffffULL << sh)) |
			((v & 0xffffffffULL) << sh);
	}
}

#define IS_VSEL(i)	(((i) & 0xff800e50) == 0xfe000a00)
#define IS_VMAXMINNM(i)	(((i) & 0xffb00e10) == 0xfe800a00)
#define IS_VRINT_RM(i)	(((i) & 0xffbc0ed0) == 0xfeb80a40)	/* VRINT{A,N,P,M} */
#define IS_VCVT_RM(i)	(((i) & 0xffbc0e50) == 0xfebc0a40)	/* VCVT{A,N,P,M} */
#define IS_VRINT_RZ(i)	(((i) & 0x0fbf0e50) == 0x0eb60a40)	/* VRINTR / VRINTZ */
#define IS_VRINT_X(i)	(((i) & 0x0fbf0ed0) == 0x0eb70a40)	/* VRINTX */

static const int rm_field[4] = { RM_A, RM_N, RM_P, RM_M };

static int s3neo_v8emu(struct pt_regs *regs, unsigned int instr)
{
	struct thread_info *ti = current_thread_info();
	struct vfp_hard_struct *h = &ti->vfpstate.hard;
	int thumb = thumb_mode(regs);
	unsigned long psr = regs->ARM_cpsr;
	unsigned int it = 0, cond = 0xe;
	int dbl = (instr >> 8) & 1, D = (instr >> 22) & 1, N = (instr >> 7) & 1, M = (instr >> 5) & 1;
	int vd = (instr >> 12) & 15, vn = (instr >> 16) & 15, vm = instr & 15;
	int d = dbl ? (D << 4 | vd) : (vd << 1 | D);
	int n = dbl ? (N << 4 | vn) : (vn << 1 | N);
	int m = dbl ? (M << 4 | vm) : (vm << 1 | M);
	const struct fmt *f = dbl ? &F64 : &F32;
	int kind;

	if (IS_VSEL(instr))
		kind = 0;
	else if (IS_VMAXMINNM(instr))
		kind = 1;
	else if (IS_VRINT_RM(instr))
		kind = 2;
	else if (IS_VCVT_RM(instr))
		kind = 3;
	else if (IS_VRINT_RZ(instr) || IS_VRINT_X(instr))
		kind = 4;
	else
		return 1;

	if (thumb) {
		it = ((psr >> 8) & 0xfc) | ((psr >> 25) & 3);
		if (it & 0xf)
			cond = it >> 4;
	} else if (kind == 4) {
		cond = instr >> 28;
	}

	if (cond_pass(cond, psr)) {
		/*
		 * No context switch between sync and flush: vfp_notifier() would
		 * save the (still enabled) hardware registers over the result.
		 */
		preempt_disable();
		vfp_sync_hwstate(ti);
		switch (kind) {
		case 0: {
			static const unsigned int vsel_cond[4] = { 0x0, 0x6, 0xa, 0xc };	/* EQ VS GE GT */

			put_reg(h, dbl, d, get_reg(h, dbl,
				cond_pass(vsel_cond[(instr >> 20) & 3], psr) ? n : m));
			break;
		}
		case 1:
			put_reg(h, dbl, d, fp_maxminnm(get_reg(h, dbl, n), get_reg(h, dbl, m),
				f, (instr >> 6) & 1));
			break;
		case 2:
			put_reg(h, dbl, d, fp_rint(get_reg(h, dbl, m), f, rm_field[(instr >> 16) & 3]));
			break;
		case 3:
			/* destination is always a single precision register */
			put_reg(h, 0, vd << 1 | D, fp_cvt(get_reg(h, dbl, m), f,
				rm_field[(instr >> 16) & 3], (instr >> 7) & 1));
			break;
		case 4: {
			int rm = (IS_VRINT_RZ(instr) && ((instr >> 7) & 1)) ? RM_Z :
				(int) ((h->fpscr >> FPSCR_RMODE_BIT) & 3);

			put_reg(h, dbl, d, fp_rint(get_reg(h, dbl, m), f, rm));
			break;
		}
		}
		vfp_flush_hwstate(ti);
		preempt_enable();
	}

	if (thumb && (it & 0xf)) {
		/* advance the IT state */
		it = (it & 7) ? ((it & 0xe0) | ((it << 1) & 0x1f)) : 0;
		psr &= ~(0x0000fc00UL | 0x06000000UL);
		psr |= ((it & 0xfc) << 8) | ((it & 3) << 25);
		regs->ARM_cpsr = psr;
	}
	regs->ARM_pc += 4;
	return 0;
}

static struct undef_hook s3neo_v8emu_hook = {
	.instr_mask	= 0x0f000e10,
	.instr_val	= 0x0e000a00,
	.cpsr_mask	= MODE_MASK,
	.cpsr_val	= USR_MODE,
	.fn		= s3neo_v8emu,
};

static int __init s3neo_v8emu_init(void)
{
	register_undef_hook(&s3neo_v8emu_hook);
	pr_info("S3NEO: ARMv8 VFP instruction emulation registered\n");
	return 0;
}
late_initcall(s3neo_v8emu_init);
#endif
