_Thread_local int tval = 5;
int *addr(void) { return &tval; }
void _start(void) {}
