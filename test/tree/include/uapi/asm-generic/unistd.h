#if !defined(_ASM_GENERIC_UNISTD_H) || defined(__SYSCALL)
#define __NR_io_setup 0
__SC_COMP(__NR_io_setup, sys_io_setup, compat_sys_io_setup)
#define __NR3264_fcntl 25
__SC_3264(__NR3264_fcntl, sys_fcntl64, sys_fcntl)
#define __NR_sample 56
__SYSCALL(__NR_sample, sys_sample)
#ifdef __ARCH_WANT_RENAMEAT
#define __NR_renameat 38
#endif
#ifdef __ARCH_WANT_SYSCALL_DEPRECATED
#define __NR_creat 1064
#endif
#if __BITS_PER_LONG == 64 && !defined(__SYSCALL_COMPAT)
#define __NR_fcntl __NR3264_fcntl
#else
#define __NR_fcntl64 __NR3264_fcntl
#endif
#endif
