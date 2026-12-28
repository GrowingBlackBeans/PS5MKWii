/*
 * PS5MKWii: emulated thread-local variables for the split rehearsal (REHEARSAL_SPLIT=1), on the build machine only.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The PS5's compiler keeps thread-local variables by name, through __emutls_get_address, and the split rehearsal is compiled the
 * same way (-femulated-tls). But this machine's libstdc++ keeps two of its own as real ones, for std::call_once, which code
 * compiled that way then looks for under the other scheme. So this answers for those two with the library's, and does the rest
 * itself. Compile without -femulated-tls.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <mutex>
#include <vector>

struct Control // as the compiler lays it out
{
    size_t size, align;
    uintptr_t index;
    const void *initial;
};

extern "C"
{
    Control once_callable __asm__("__emutls_v._ZSt15__once_callable") = {sizeof(void *), alignof(void *), 0, nullptr};
    Control once_call __asm__("__emutls_v._ZSt11__once_call") = {sizeof(void *), alignof(void *), 0, nullptr};

    void *__emutls_get_address(Control *c)
    {
        if (c == &once_callable)
            return &std::__once_callable;
        if (c == &once_call)
            return &std::__once_call;
        static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        static uintptr_t next = 0;
        thread_local std::vector<void *> values; // left to the end of the process: a test's threads are few
        uintptr_t index = __atomic_load_n(&c->index, __ATOMIC_ACQUIRE);
        if (index == 0)
        {
            pthread_mutex_lock(&mutex);
            if (c->index == 0)
                __atomic_store_n(&c->index, ++next, __ATOMIC_RELEASE);
            index = c->index;
            pthread_mutex_unlock(&mutex);
        }
        if (values.size() <= index)
            values.resize(index + 1);
        if (values[index] == nullptr)
        {
            const size_t align = c->align < sizeof(void *) ? sizeof(void *) : c->align;
            void *p = aligned_alloc(align, (c->size + align - 1) / align * align);
            if (p == nullptr)
                abort();
            if (c->initial != nullptr)
                memcpy(p, c->initial, c->size);
            else
                memset(p, 0, c->size);
            values[index] = p;
        }
        return values[index];
    }
}
