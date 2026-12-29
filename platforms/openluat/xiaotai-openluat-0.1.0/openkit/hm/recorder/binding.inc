/* SPDX-License-Identifier: MIT
 * Part of platform/device_binding.c. Only the private HTTPS request borrows the bearer token. */
bool rec_binding_hash(uint8_t digest[16])
{
    binding_nvm_record_t source = {0};
    uint8_t hash[32];
    liot_rtos_enter_critical();
    bool valid = s_have_credentials && s_credentials.device_key[0] &&
                 s_credentials.device_id[0];
    if (valid) source = s_credentials;
    liot_rtos_exit_critical();
    if (valid) {
        valid = mbedtls_sha256_ret((const unsigned char *)source.device_key,
                                   strlen(source.device_key), hash, 0) == 0;
        if (valid) memcpy(digest, hash, 16);
    }
    binding_secure_zero(hash, sizeof(hash));
    binding_secure_zero(&source, sizeof(source));
    return valid;
}

int rec_http(const demo_binding_service_context_t *expected, const char *path,
             rec_body_t *body, char *response, int *status)
{
    char token[BIND_MQTT_TOKEN_MAX] = {0};
    *status = 0;
    response[0] = 0;
    if (!demo_binding_service_context_current(expected) || !s_rec_service ||
        (body ? (strcmp(path, "/v1/recognition/requests") || !body->head || !body->tail ||
                 !body->source || !body->next || !body->file_size ||
                 !body->head_size || !body->tail_size || body->head_size>REC_FORM_MAX ||
                 body->tail_size>REC_FORM_MAX || body->file_size>REC_POST_MAX ||
                 body->size!=body->head_size+body->file_size+body->tail_size ||
                 body->size>REC_POST_MAX) :
         strcmp(path, REC_NEGOTIATE_PATH) && strcmp(path, "/v1/recognition/config") &&
         strncmp(path, "/v1/recognition/requests/",
                 sizeof("/v1/recognition/requests/")-1U)) ||
        strspn(path, "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(path))
        return -1;
    int result = -1;
    if (demo_formal_mqtt_copy_token(token, sizeof(token)) &&
        binding_secret_valid(token, sizeof(token)) &&
        demo_binding_service_context_current(expected) && !rec_cancelled())
        result = rec_exchange(expected, path, token, BIND_PDP_CID, body, response, status);
    binding_secure_zero(token, sizeof(token));
    if (!demo_binding_service_context_current(expected)) result = BIND_ERR_NETWORK_CHANGED;
    if (result) response[0] = 0;
    return result;
}
