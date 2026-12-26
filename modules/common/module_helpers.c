#include "module_api.h"

#include <stddef.h>

static const jbn_module_dispatch_t *active_dispatch = NULL;

void jbn_module_register(const jbn_module_dispatch_t *dispatch)
{
    active_dispatch = dispatch;
}

const jbn_module_dispatch_t *jbn_module_get_dispatch(void)
{
    return active_dispatch;
}
