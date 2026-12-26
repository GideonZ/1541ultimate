/* Program to debug in tb_jtag_cosim */
#define UART (*(volatile unsigned char *)0x10000010)

struct item { int nr; const char *name; };

volatile int counter;
volatile int results[8];
struct item item = { 42, "answer" };

__attribute__((noinline)) int fib(int n)
{
    if (n < 2)
        return n;
    return fib(n - 1) + fib(n - 2);
}

__attribute__((noinline)) void print(const char *s)
{
    while (*s)
        UART = *s++;
}

int main(void)
{
    for (;;) {
        results[counter & 7] = fib(counter & 7);
        counter++;
        if ((counter & 7) == 0)
            print("round\n");
    }
}

__asm__(".section .init\n"
        ".globl _start\n"
        "_start: la sp, _stack\n"
        "li ra, 0\n"
        "j main\n"
        ".previous\n");
