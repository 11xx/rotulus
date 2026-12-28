#include "lazy.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

bool rot_lazy_loads(const char *soname) {
    return dlopen(soname, RTLD_LAZY | RTLD_LOCAL) != NULL;
}

void *rot_lazy_find(const char *soname, const char *name) {
    void *lib = dlopen(soname, RTLD_LAZY | RTLD_LOCAL);
    void *found = lib ? dlsym(lib, name) : NULL;
    if (!found) {
        const char *why = dlerror();
        fprintf(stderr, "rotulus: %s\n", why ? why : soname);
        _Exit(2);
    }
    return found;
}
