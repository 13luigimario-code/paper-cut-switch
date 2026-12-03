/* Emulated thread-local storage for clang's objects on Nintendo Switch (cmake/toolchains/switch.cmake).
 *
 * libnx keeps each thread's pointer behind TPIDRRO_EL0, which GCC reaches with -mtp=soft and clang can't, so
 * clang compiles _Thread_local and thread_local with -femulated-tls: every access calls __emutls_get_address with
 * the variable's control block, and this file gives each thread its own copy, made on first use from the
 * variable's initial value (or zeros). The copies hang off one pthread key; a thread's are freed when it ends,
 * after the other keys' destructors have had their turn (a C++ thread_local's destructor may still use another).
 * (GCC-built code, libstdc++, SDL and Dawn, keeps libnx's native TLS; the two never share a variable.) */
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* the layout clang and GCC both emit for each thread-local variable */
typedef struct __emutls_control {
    size_t size;
    size_t align;
    union {
        uintptr_t index; /* 0 until the variable is first used; then its slot + 1 */
        void* address;
    } object;
    void* value; /* the initial value, or NULL for zeros */
} __emutls_control;

typedef struct {
    size_t count;     /* slots */
    int rounds;       /* destructor rounds waited */
    void* objects[];  /* per variable: this thread's copy */
} EmutlsArray;

static pthread_key_t sKey;
static pthread_once_t sOnce = PTHREAD_ONCE_INIT;
static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t sNextIndex;

#ifndef PTHREAD_DESTRUCTOR_ITERATIONS
#define PTHREAD_DESTRUCTOR_ITERATIONS 4
#endif

static void freeArray(void* p) {
    EmutlsArray* array = (EmutlsArray*)p;
    size_t i;
    if (array == NULL) {
        return;
    }
    /* wait a round or two: other keys' destructors (C++ thread_locals) may still read these */
    if (array->rounds < PTHREAD_DESTRUCTOR_ITERATIONS - 1) {
        array->rounds++;
        pthread_setspecific(sKey, array);
        return;
    }
    for (i = 0; i < array->count; i++) {
        free(array->objects[i]);
    }
    free(array);
}

static void makeKey(void) {
    pthread_key_create(&sKey, freeArray);
}

static uintptr_t indexOf(__emutls_control* control) {
    uintptr_t index = __atomic_load_n(&control->object.index, __ATOMIC_ACQUIRE);
    if (index == 0) {
        pthread_mutex_lock(&sLock);
        index = control->object.index;
        if (index == 0) {
            index = ++sNextIndex;
            __atomic_store_n(&control->object.index, index, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&sLock);
    }
    return index;
}

static void* newObject(const __emutls_control* control) {
    size_t align = control->align < sizeof(void*) ? sizeof(void*) : control->align;
    void* object = memalign(align, control->size != 0 ? control->size : 1);
    if (object == NULL) {
        abort();
    }
    if (control->value != NULL) {
        memcpy(object, control->value, control->size);
    } else {
        memset(object, 0, control->size);
    }
    return object;
}

void* __emutls_get_address(__emutls_control* control) {
    uintptr_t index;
    EmutlsArray* array;
    pthread_once(&sOnce, makeKey);
    index = indexOf(control);
    array = (EmutlsArray*)pthread_getspecific(sKey);
    if (array == NULL || array->count < index) {
        /* room for this variable and a few more */
        size_t count = index + 16;
        EmutlsArray* grown = (EmutlsArray*)realloc(array, sizeof(EmutlsArray) + count * sizeof(void*));
        if (grown == NULL) {
            abort();
        }
        if (array == NULL) {
            grown->count = 0;
            grown->rounds = 0;
        }
        memset(grown->objects + grown->count, 0, (count - grown->count) * sizeof(void*));
        grown->count = count;
        array = grown;
        pthread_setspecific(sKey, array);
    }
    if (array->objects[index - 1] == NULL) {
        array->objects[index - 1] = newObject(control);
    }
    return array->objects[index - 1];
}

/* (GCC's runtime has this too, for common symbols; clang never calls it) */
void __emutls_register_common(__emutls_control* control, size_t size, size_t align, void* templ) {
    if (control->size < size) {
        control->size = size;
        control->value = NULL;
    }
    if (control->align < align) {
        control->align = align;
    }
    if (templ != NULL && size == control->size) {
        control->value = templ;
    }
}
