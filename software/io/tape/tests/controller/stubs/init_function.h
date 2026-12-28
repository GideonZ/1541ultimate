#ifndef TAPE_CONTROLLER_TEST_INIT_FUNCTION_H
#define TAPE_CONTROLLER_TEST_INIT_FUNCTION_H
struct InitFunction {
    InitFunction(const char *, void (*)(void *, void *), void *, void *, int = 0) { }
};
#endif
