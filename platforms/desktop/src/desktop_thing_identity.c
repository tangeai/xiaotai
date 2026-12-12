#include "desktop_thing_identity.h"

#include <string.h>

bool desktop_identity_valid(const desktop_thing_identity_t *identity)
{
    if (!identity || identity->mac[17] || !memchr(identity->id, 0, sizeof(identity->id)) ||
        !memchr(identity->key, 0, sizeof(identity->key)) || (!!identity->id[0] != !!identity->key[0]))
        return false;
    for (unsigned i = 0; i < 17; ++i) {
        const unsigned char digit = (unsigned char)identity->mac[i];
        if (i % 3 == 2) {
            if (digit != ':') return false;
        } else if (!digit || !strchr("0123456789ABCDEFabcdef", digit)) {
            return false;
        }
    }
    return true;
}
