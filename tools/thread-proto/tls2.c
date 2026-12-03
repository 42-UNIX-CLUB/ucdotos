_Thread_local int ta = 5;
_Thread_local char tb[100];
_Thread_local long long tc __attribute__((aligned(16))) = 9;
extern char __tls_size[] __attribute__((weak)), __tls_align[] __attribute__((weak)), __tls_base_sym[] __attribute__((weak));
int *addr_a(void) { return &ta; }
long long *addr_c(void) { return &tc; }
char *addr_b(void) { return tb; }
void _start(void) {}
