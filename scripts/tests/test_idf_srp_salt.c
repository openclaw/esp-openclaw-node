#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "srp_sdk.h"
#include "esp_srp.h"

static size_t allocations;
static size_t random_calls;
static size_t zero_prefix;

void *srp_test_malloc(size_t size)
{
    void *result = malloc(size);
    if (result) ++allocations;
    return result;
}

void *srp_test_calloc(size_t count, size_t size)
{
    void *result = calloc(count, size);
    if (result) ++allocations;
    return result;
}

void srp_test_free(void *pointer)
{
    if (pointer) {
        assert(allocations > 0);
        --allocations;
        free(pointer);
    }
}

void esp_fill_random(void *buffer, size_t length)
{
    assert(length == 16);
    ++random_calls;
    assert(random_calls <= 2);
    memset(buffer, 0x5a, length);
    if (random_calls == 1) memset(buffer, 0, zero_prefix);
}

int main(void)
{
    /* IDF retries a leading zero with a fresh full-width draw. */
    for (zero_prefix = 0; zero_prefix <= 16; ++zero_prefix) {
        random_calls = 0;
        char *salt = NULL;
        char *verifier = NULL;
        int verifier_length = 0;
        esp_err_t result = esp_srp_gen_salt_verifier(
            "openclaw", 8, "synthetic-test-password", 23,
            &salt, 16, &verifier, &verifier_length);
        assert(random_calls == (zero_prefix ? 2 : 1));
        assert(result == ESP_OK && salt && verifier);
        assert(verifier_length > 0 && verifier_length <= 384);
        for (size_t i = 0; i < 16; ++i) assert((unsigned char)salt[i] == 0x5a);
        srp_test_free(salt);
        srp_test_free(verifier);
        assert(allocations == 0);
    }
    puts("actual IDF SRP/MPI: full-width success, leading zeros retried, cleanup balanced");
    return 0;
}
