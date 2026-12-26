#ifndef COMMON_WINDOWSREGISTRY_H
#define COMMON_WINDOWSREGISTRY_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Values under HKEY_LOCAL_MACHINE\subkey; false where there is none of that type */

/* A REG_QWORD */
bool common_registry_read_u64(uint64_t *value, const char *subkey, const char *name);
/* A REG_SZ, unexpanded, cut to fit size octets with its terminator; "" when there is none */
bool common_registry_read_string(char *value, size_t size, const char *subkey, const char *name);

RETRO_END_DECLS

#endif
