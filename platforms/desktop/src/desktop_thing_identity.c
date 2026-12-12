#include "desktop_thing_identity.h"

#include <openssl/crypto.h>
#include <string.h>

bool desktop_identity_valid(const desktop_thing_identity_t *identity)
{
    if (!identity || identity->mac[17] || !memchr(identity->id, 0, sizeof(identity->id)) ||
        !memchr(identity->key, 0, sizeof(identity->key)) || (!!identity->id[0] != !!identity->key[0]) ||
        !memchr(identity->rtc_client, 0, sizeof(identity->rtc_client)) ||
        (identity->rtc_client[0] && !identity->id[0]) ||
        !memchr(identity->pending_client, 0, sizeof(identity->pending_client)) ||
        !memchr(identity->pending_token, 0, sizeof(identity->pending_token)) ||
        (!!identity->pending_client[0] != !!identity->pending_token[0]) ||
        (identity->pending_client[0] && !identity->id[0]) ||
        (identity->broker_confirmed != 0 && (identity->broker_confirmed != 1 || !identity->pending_client[0])))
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


bool desktop_identity_decode(desktop_thing_identity_t *identity, const void *bytes, size_t size)
{
    /* Older protected records ended after key or broker_confirmed. */
    if (size != offsetof(desktop_thing_identity_t, pending_client) &&
        size != offsetof(desktop_thing_identity_t, rtc_client) && size != sizeof(*identity))
        return false;
    desktop_thing_identity_t record = {0};
    memcpy(&record, bytes, size);
    const bool valid = desktop_identity_valid(&record);
    if (valid) *identity = record;
    OPENSSL_cleanse(&record, sizeof(record));
    return valid;
}
