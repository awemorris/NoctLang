/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2025, 2026, Awe Morris
 */

/*
 * A model of the riscv64 JIT on a 64-bit little-endian host.
 *
 * The riscv64 backend is compiled for the host, and the code it emits is
 * executed by a small RV64 interpreter that works on the memory of the host
 * and calls the helpers directly.  The model stops the process at
 *  - a load from the JIT code: constants must be built by instructions
 *  - a load or a store off its natural boundary
 *  - an instruction that the model does not know
 *
 * With RISCV64_MODEL_SELFTEST the file is a program that checks the constant
 * loader alone.  Without it the file replaces the JIT of the "noct" command.
 */

#include <noct/c89compat.h>

/* Select the riscv64 backend on the host. */
#undef NOCT_ARCH_X86_64
#undef NOCT_ARCH_ARM64
#define NOCT_ARCH_RISCV64

#if defined(RISCV64_MODEL_SELFTEST)
#include "jit.c"
#else
#define jit_build	model_backend_build
#include "jit.c"
#undef jit_build
#endif

#include <stdint.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>

#define MODEL_FUNC_MAX	65536
#define MODEL_CODE_MAX	1024
#define MODEL_STACK	4096

struct model_func {
	const void *bytecode;
	const uint32_t *code;
};

struct model_code {
	uintptr_t top;
	uintptr_t end;
};

typedef bool (*model_helper)(uint64_t, uint64_t, uint64_t, uint64_t,
			     uint64_t, uint64_t, uint64_t, uint64_t);

static struct model_func model_func[MODEL_FUNC_MAX];
static struct model_code model_code[MODEL_CODE_MAX];
static int model_code_count;
static pthread_mutex_t model_lock = PTHREAD_MUTEX_INITIALIZER;

static void
model_fail(const char *what, uintptr_t pc, uint32_t word, uint64_t value)
{
	fflush(stdout);
	fprintf(stderr, "riscv64 model: %s: pc=%#" PRIxPTR " word=%08x value=%#" PRIx64 "\n",
		what, pc, (unsigned int)word, value);
	abort();
}

/* Tell whether an address is inside the emitted code. */
static bool
model_is_code(uintptr_t addr)
{
	int i;

	for (i = 0; i < model_code_count; i++) {
		if (addr >= model_code[i].top && addr < model_code[i].end)
			return true;
	}
	return false;
}

static void
model_check_access(uintptr_t pc, uint32_t word, uint64_t addr, uint32_t size, bool load)
{
	if ((addr & (size - 1)) != 0)
		model_fail("misaligned access", pc, word, addr);
	if (load && model_is_code((uintptr_t)addr))
		model_fail("load from the code", pc, word, addr);
}

static uint64_t
model_sext(uint64_t v, int bits)
{
	return (uint64_t)((int64_t)(v << (64 - bits)) >> (64 - bits));
}

/*
 * Run from pc until it reaches end, which is never fetched.
 */
static void
model_run(uintptr_t pc, uintptr_t end, uint64_t x[32])
{
	float f[32];
	float fa;
	float fb;
	uint64_t a;
	uint64_t b;
	uint64_t r;
	uint64_t imm;
	uint64_t addr;
	uintptr_t next;
	uint32_t w;
	uint32_t rd;
	uint32_t f3;
	uint32_t f7;
	bool taken;

	memset(f, 0, sizeof(f));
	while (pc != end) {
		if (!model_is_code(pc)) {
			/* A helper: call it and return to ra. */
			if ((x[2] & 15) != 0)
				model_fail("misaligned stack", pc, 0, x[2]);
			x[10] = ((model_helper)pc)(x[10], x[11], x[12], x[13],
						   x[14], x[15], x[16], x[17]);
			pc = (uintptr_t)x[1];
			continue;
		}
		w = *(const uint32_t *)pc;
		rd = (w >> 7) & 31;
		f3 = (w >> 12) & 7;
		f7 = w >> 25;
		a = x[(w >> 15) & 31];
		b = x[(w >> 20) & 31];
		imm = model_sext(w >> 20, 12);
		next = pc + 4;
		r = x[rd];
		switch (w & 0x7f) {
		case 0x37:	/* LUI */
			r = model_sext(w & 0xfffff000, 32);
			break;
		case 0x17:	/* AUIPC */
			r = pc + model_sext(w & 0xfffff000, 32);
			break;
		case 0x13:	/* OP-IMM */
			if (f3 == 0)
				r = a + imm;
			else if (f3 == 1 && (w >> 26) == 0)
				r = a << ((w >> 20) & 63);
			else if (f3 == 6)
				r = a | imm;
			else if (f3 == 7)
				r = a & imm;
			else
				model_fail("unknown instruction", pc, w, 0);
			break;
		case 0x1b:	/* ADDIW */
			if (f3 != 0)
				model_fail("unknown instruction", pc, w, 0);
			r = model_sext(a + imm, 32);
			break;
		case 0x33:	/* OP */
			if (f7 == 0 && f3 == 0)
				r = a + b;
			else if (f7 == 0x20 && f3 == 0)
				r = a - b;
			else if (f7 == 0 && f3 == 7)
				r = a & b;
			else if (f7 == 0 && f3 == 6)
				r = a | b;
			else if (f7 == 0 && f3 == 4)
				r = a ^ b;
			else
				model_fail("unknown instruction", pc, w, 0);
			break;
		case 0x3b:	/* OP-32 */
			if (f7 == 0 && f3 == 0)
				r = model_sext(a + b, 32);
			else if (f7 == 0x20 && f3 == 0)
				r = model_sext(a - b, 32);
			else if (f7 == 1 && f3 == 0)
				r = model_sext(a * b, 32);
			else if (f7 == 0 && f3 == 1)
				r = model_sext(a << (b & 31), 32);
			else if (f7 == 0 && f3 == 5)
				r = model_sext((uint32_t)a >> (b & 31), 32);
			else if (f7 == 0x20 && f3 == 5)
				r = (uint64_t)(int64_t)((int32_t)a >> (b & 31));
			else
				model_fail("unknown instruction", pc, w, 0);
			break;
		case 0x03:	/* LOAD */
			addr = a + imm;
			model_check_access(pc, w, addr, 1u << (f3 & 3), true);
			switch (f3) {
			case 0: r = (uint64_t)(int64_t)*(int8_t *)addr; break;
			case 1: r = (uint64_t)(int64_t)*(int16_t *)addr; break;
			case 2: r = (uint64_t)(int64_t)*(int32_t *)addr; break;
			case 3: r = *(uint64_t *)addr; break;
			case 4: r = *(uint8_t *)addr; break;
			case 5: r = *(uint16_t *)addr; break;
			case 6: r = *(uint32_t *)addr; break;
			default: model_fail("unknown instruction", pc, w, 0);
			}
			break;
		case 0x23:	/* STORE */
		case 0x27:	/* FSW */
			addr = a + model_sext((f7 << 5) | rd, 12);
			model_check_access(pc, w, addr, 1u << (f3 & 3), false);
			if ((w & 0x7f) == 0x27 && f3 == 2)
				memcpy((void *)addr, &f[(w >> 20) & 31], 4);
			else if ((w & 0x7f) == 0x23 && f3 < 4)
				memcpy((void *)addr, &b, (size_t)1 << f3);
			else
				model_fail("unknown instruction", pc, w, 0);
			break;
		case 0x07:	/* FLW */
			addr = a + imm;
			if (f3 != 2)
				model_fail("unknown instruction", pc, w, 0);
			model_check_access(pc, w, addr, 4, true);
			memcpy(&f[rd], (void *)addr, 4);
			break;
		case 0x53:	/* OP-FP, single */
			fa = f[(w >> 15) & 31];
			fb = f[(w >> 20) & 31];
			switch (f7) {
			case 0x00: f[rd] = fa + fb; break;
			case 0x04: f[rd] = fa - fb; break;
			case 0x08: f[rd] = fa * fb; break;
			case 0x0c: f[rd] = fa / fb; break;
			default: model_fail("unknown instruction", pc, w, 0);
			}
			break;
		case 0x63:	/* BRANCH */
			taken = false;
			switch (f3) {
			case 0: taken = a == b; break;
			case 1: taken = a != b; break;
			case 4: taken = (int64_t)a < (int64_t)b; break;
			case 5: taken = (int64_t)a >= (int64_t)b; break;
			default: model_fail("unknown instruction", pc, w, 0);
			}
			imm = model_sext(((w >> 31) << 12) | (((w >> 7) & 1) << 11) |
					 ((f7 & 0x3f) << 5) | (((w >> 8) & 15) << 1), 13);
			if (taken)
				next = pc + (uintptr_t)imm;
			break;
		case 0x6f:	/* JAL */
			imm = model_sext(((w >> 31) << 20) | (((w >> 12) & 0xff) << 12) |
					 (((w >> 20) & 1) << 11) | (((w >> 21) & 0x3ff) << 1), 21);
			r = next;
			next = pc + (uintptr_t)imm;
			break;
		case 0x67:	/* JALR */
			r = next;
			/* Bit 0 is kept: a helper of the host may be at an odd address. */
			next = (uintptr_t)(a + imm);
			break;
		default:
			model_fail("unknown instruction", pc, w, 0);
		}
		if (rd != 0) {
			switch (w & 0x7f) {
			case 0x23: case 0x27: case 0x07: case 0x53: case 0x63:
				break;
			default:
				x[rd] = r;
			}
		}
		pc = next;
	}
}

#if !defined(RISCV64_MODEL_SELFTEST)

/* Stands for the emitted code in every compiled function. */
static bool
model_enter(struct rt_env *env)
{
	uint64_t stack[MODEL_STACK / 8];
	uint64_t x[32];
	const void *bytecode;
	uintptr_t code;
	uint64_t sp;
	size_t i;

	bytecode = env->frame->func->bytecode;
	i = ((uintptr_t)bytecode >> 4) % MODEL_FUNC_MAX;
	while (model_func[i].bytecode != bytecode)
		i = (i + 1) % MODEL_FUNC_MAX;
	code = (uintptr_t)model_func[i].code;

	/* Any address outside of the code works as the return address. */
	memset(x, 0x5a, sizeof(x));
	x[0] = 0;
	sp = (uint64_t)(uintptr_t)&stack[MODEL_STACK / 8] & ~(uint64_t)15;
	x[1] = (uint64_t)(uintptr_t)stack;
	x[2] = sp;
	x[10] = (uint64_t)(uintptr_t)env;
	model_run(code, (uintptr_t)stack, x);
	if (x[2] != sp || x[26] != 0x5a5a5a5a5a5a5a5aULL || x[27] != x[26])
		model_fail("callee-saved register lost", code, 0, x[2]);
	return x[10] != 0;
}

/* Build by the riscv64 backend, then hand the code to the model. */
bool
jit_build(struct rt_env *env, struct rt_func *func)
{
	struct rt_jit_slab *slab;
	size_t i;

	if (!model_backend_build(env, func))
		return false;

	pthread_mutex_lock(&model_lock);
	slab = (struct rt_jit_slab *)env->vm->jit_slab_current;
	for (i = 0; i < (size_t)model_code_count; i++) {
		if (model_code[i].top == (uintptr_t)slab->base)
			break;
	}
	if (i == MODEL_CODE_MAX)
		model_fail("too many slabs", 0, 0, 0);
	model_code[i].top = (uintptr_t)slab->base;
	model_code[i].end = (uintptr_t)slab->end;
	if (i == (size_t)model_code_count)
		model_code_count++;

	i = ((uintptr_t)func->bytecode >> 4) % MODEL_FUNC_MAX;
	while (model_func[i].bytecode != NULL && model_func[i].bytecode != func->bytecode)
		i = (i + 1) % MODEL_FUNC_MAX;
	model_func[i].code = (const uint32_t *)(uintptr_t)func->jit_code;
	model_func[i].bytecode = func->bytecode;
	pthread_mutex_unlock(&model_lock);

	func->jit_code = model_enter;
	return true;
}

#else /* !defined(RISCV64_MODEL_SELFTEST) */

static uint32_t code_area[64];
static int longest;
static unsigned long checked;

/* Emit one constant at a slot of the area, run it, and compare. */
static void
check_li(uint64_t value, uint32_t slot, uint32_t rd, bool is_32)
{
	struct rt_jit_context ctx;
	uint64_t x[32];
	uint64_t want;
	uint32_t *p;
	uint32_t i;
	bool ok;

	memset(&ctx, 0, sizeof(ctx));
	ctx.code = &code_area[slot];
	ctx.code_end = &code_area[64];
	want = is_32 ? (uint64_t)(int64_t)(int32_t)value : value;
	ok = jit_put_li64(&ctx, rd, want);
	if (!ok)
		model_fail("not emitted", 0, 0, value);

	/* Only LUI, AUIPC, OP-IMM and ADDIW may appear. */
	for (p = &code_area[slot]; p != ctx.code; p++) {
		if ((*p & 0x7f) != 0x37 && (*p & 0x7f) != 0x17 &&
		    (*p & 0x7f) != 0x13 && (*p & 0x7f) != 0x1b)
			model_fail("not an arithmetic instruction", (uintptr_t)p, *p, value);
	}
	if ((uint32_t *)ctx.code - &code_area[slot] > longest)
		longest = (int)((uint32_t *)ctx.code - &code_area[slot]);

	for (i = 0; i < 32; i++)
		x[i] = i == 0 ? 0 : 0xdeadbeef00000000ULL + i;
	model_run((uintptr_t)&code_area[slot], (uintptr_t)ctx.code, x);
	for (i = 1; i < 32; i++) {
		if (x[i] != (i == rd ? want : 0xdeadbeef00000000ULL + i))
			model_fail("wrong value", (uintptr_t)&code_area[slot], i, value);
	}
	checked++;
}

int
main(void)
{
	static const uint64_t step[] = {
		0, 1, 2, 0x7fe, 0x7ff, 0x800, 0x801, 0xfff, 0x1000, 0x1001
	};
	uint64_t base;
	uint64_t seed;
	uint64_t delta;
	size_t i;
	uint32_t slot;
	uint32_t bit;
	int sign;

	model_code[0].top = (uintptr_t)code_area;
	model_code[0].end = (uintptr_t)&code_area[64];
	model_code_count = 1;

	for (slot = 0; slot < 2; slot++) {
		/* Around every power of two, and around 2 GiB from the code. */
		for (bit = 0; bit < 64 * 3; bit++) {
			base = (uint64_t)1 << (bit % 64);
			if (bit / 64 == 1)
				base = 0 - base;
			else if (bit / 64 == 2)
				base = (uint64_t)(uintptr_t)&code_area[slot] +
					(bit % 2 ? base : 0 - base);
			for (i = 0; i < sizeof(step) / sizeof(step[0]); i++) {
				for (sign = 0; sign < 2; sign++) {
					delta = sign ? 0 - step[i] : step[i];
					check_li(base + delta, slot, REG_T0, false);
					check_li(base + delta, slot, REG_A7, true);
				}
			}
		}

		/* Bit patterns of every length. */
		seed = 0x9e3779b97f4a7c15ULL;
		for (i = 0; i < 400000; i++) {
			seed ^= seed << 13;
			seed ^= seed >> 7;
			seed ^= seed << 17;
			check_li((uint64_t)((int64_t)seed >> (i % 64)), slot, REG_A2, false);
			check_li(seed << (i % 64), slot, REG_A2, false);
			check_li(seed, slot, REG_A2, true);
		}
	}

	printf("riscv64 constants: %lu checked, %d instructions at most\n", checked, longest);
	return longest <= 8 ? 0 : 1;
}

#endif /* !defined(RISCV64_MODEL_SELFTEST) */
