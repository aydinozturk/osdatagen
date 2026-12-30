/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2020 Someone
 */
#ifndef _LINUX_SAMPLE_H
#define _LINUX_SAMPLE_H

/**
 * struct sample_dev - a sample device
 * @id: identifier
 */
struct sample_dev {
	int id;
	struct { int x; } inner;
};

/* typedef'd anonymous struct */
typedef struct {
	unsigned long flags;
} sample_flags_t;

enum { SAMPLE_A, SAMPLE_B };

/**
 * sample_open() - open a sample device
 * @dev: device
 *
 * Returns 0 on success.
 */
extern int __must_check sample_open(struct sample_dev *dev);

#ifdef CONFIG_SAMPLE_SMP
/* only with SMP */
static inline int sample_cpu(void) { return 1; }
#else
/* uniprocessor variant */
static inline int sample_cpu(void) { return 0; }
#endif

#if IS_ENABLED(CONFIG_SAMPLE_MOD)
int sample_mod_fn(void);
#endif

#if defined(CONFIG_UNKNOWN_THING) && FOO_BAR > 3
int maybe_fn(void);
#endif

/* sum two ints */
#define SAMPLE_ADD(a, b) ((a) + (b))
#define SAMPLE_CONST 42

static __always_inline void __sample_helper(int *p) { if (p) { *p = '}'; } }

DECLARE_SOMETHING(foo)
static inline int after_macro(void) { const char *s = "{ not a brace"; return s[0]; }

#if 0
int dead_code(void) { {
#endif

typedef int (*sample_cb_t)(struct sample_dev *dev, void *data);

asmlinkage long sys_sample(int fd, const char __user *buf);

static DEFINE_MUTEX(sample_lock);
static const struct ops sample_ops = { .open = sample_open, };

#endif /* _LINUX_SAMPLE_H */
