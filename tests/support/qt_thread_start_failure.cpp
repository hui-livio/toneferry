#include <cerrno>
#include <pthread.h>

/* Preloaded only by the Qt device thread startup regression. */
extern "C" int pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*)
{
    return EAGAIN;
}
