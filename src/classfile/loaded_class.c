#include "loaded_class.h"
#include "loader.h"
#include <stdlib.h>
#include <string.h>

static char *lc_strdup(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static int lc_init_method(LoadedClass *self, const char *name)
{
    if (!self || !name || !name[0])
        return -1;
    char *copy = lc_strdup(name);
    if (!copy)
        return -1;
    free(self->name);
    self->name = copy;
    self->is_string_class = (strcmp(copy, "java/lang/String") == 0);
    self->is_inet_class = (strncmp(copy, "java/net/Inet", 13) == 0);
    self->is_object_class = (copy[0] == 'j' && strcmp(copy, "java/lang/Object") == 0);
    self->wk = csg_well_known_id(copy);
    return 0;
}

static void lc_release_fields(LoadedClass *self)
{
    if (!self)
        return;
    free(self->name);
    self->cf.free(&self->cf);
    free(self->bytes);
    free(self->statics);
    free(self->call_sites);
    free(self->cp_field_res);
    cp_method_res_dispose(self->cp_method_res, self->cp_res_cap);
    free(self->cp_class_res);
    free(self->iface_cache);
    free(self->refl_cache);
    free(self->inst_slot_proto);
    free(self->inst_slot_kinds);
    free(self->inst_field_slot);
    free(self->static_field_slot);
    free(self->dispatch);
    free(self->method_index);
    free(self->super_chain);
    self->super_chain = NULL;
    self->super_depth = 0;

    self->name = NULL;
    self->bytes = NULL;
    self->bytes_len = 0;
    self->statics = NULL;
    self->call_sites = NULL;
    self->cp_field_res = NULL;
    self->cp_method_res = NULL;
    self->cp_class_res = NULL;
    self->cp_res_cap = 0;
    self->iface_cache = NULL;
    self->refl_cache = NULL;
    self->inst_slot_proto = NULL;
    self->inst_slot_kinds = NULL;
    self->inst_field_slot = NULL;
    self->static_field_slot = NULL;
    self->dispatch = NULL;
    self->method_index = NULL;
}

static void lc_free_method(LoadedClass *self)
{
    lc_release_fields(self);
}

static void lc_destroy_method(LoadedClass *self)
{
    if (!self)
        return;
    lc_release_fields(self);
    free(self);
}

static void lc_bind_methods(LoadedClass *lc)
{
    lc->init = lc_init_method;
    lc->free = lc_free_method;
    lc->destroy = lc_destroy_method;
}

LoadedClass *loaded_class_create(void)
{
    LoadedClass *lc = (LoadedClass *)calloc(1, sizeof(*lc));
    if (!lc)
        return NULL;
    lc->classloader_handle = -1;
    lc_bind_methods(lc);
    return lc;
}

void loaded_class_destroy(LoadedClass *lc)
{
    if (!lc)
        return;
    if (lc->destroy)
        lc->destroy(lc);
    else
    {
        lc_release_fields(lc);
        free(lc);
    }
}