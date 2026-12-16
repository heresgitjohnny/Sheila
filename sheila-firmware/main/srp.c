#include "srp.h"
#include <stdlib.h>
#include <string.h>
#include "mbedtls/base64.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

#define TRY(x) do { if ((ret = (x)) != 0) goto done; } while (0)

// The 3072-bit group from RFC 3526, which Cognito uses with g = 2.
static const char N_HEX[] =
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
    "020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
    "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
    "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB"
    "9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"
    "3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33"
    "A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864"
    "D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"
    "08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";

static const mbedtls_md_info_t *sha256(void) { return mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); }

// Cognito hashes numbers as signed big-endian bytes: a leading zero if the top bit is set.
static int padded(const mbedtls_mpi *x, uint8_t *out, size_t size, size_t *len)
{
    size_t n = mbedtls_mpi_bitlen(x) / 8 + 1;
    if (n > size) return MBEDTLS_ERR_MPI_BUFFER_TOO_SMALL;
    *len = n;
    return mbedtls_mpi_write_binary(x, out, n);
}

static int hash_pair(const mbedtls_mpi *x, const mbedtls_mpi *y, mbedtls_mpi *out)
{
    uint8_t buf[2 * 385], digest[32];
    size_t n, m;
    int ret;
    TRY(padded(x, buf, 385, &n));
    TRY(padded(y, buf + n, 385, &m));
    TRY(mbedtls_md(sha256(), buf, n + m, digest));
    TRY(mbedtls_mpi_read_binary(out, digest, 32));
done:
    return ret;
}

int srp_begin(srp_t *s, const uint8_t secret_a[128], char A_hex[SRP_HEX])
{
    int ret;
    size_t len;
    mbedtls_mpi_init(&s->N);
    mbedtls_mpi_init(&s->g);
    mbedtls_mpi_init(&s->a);
    mbedtls_mpi_init(&s->A);
    TRY(mbedtls_mpi_read_string(&s->N, 16, N_HEX));
    TRY(mbedtls_mpi_lset(&s->g, 2));
    TRY(mbedtls_mpi_read_binary(&s->a, secret_a, 128));
    TRY(mbedtls_mpi_exp_mod(&s->A, &s->g, &s->a, &s->N, NULL));
    TRY(mbedtls_mpi_write_string(&s->A, 16, A_hex, SRP_HEX, &len));
done:
    return ret;
}

static int md_parts(const char *parts[], int count, uint8_t out[32])
{
    mbedtls_md_context_t md;
    int ret;
    mbedtls_md_init(&md);
    TRY(mbedtls_md_setup(&md, sha256(), 0));
    TRY(mbedtls_md_starts(&md));
    for (int i = 0; i < count; i++)
        TRY(mbedtls_md_update(&md, (const uint8_t *)parts[i], strlen(parts[i])));
    TRY(mbedtls_md_finish(&md, out));
done:
    mbedtls_md_free(&md);
    return ret;
}

int srp_sign(srp_t *s, const char *pool, const char *user, const char *password,
             const char *salt_hex, const char *B_hex, const char *secret_block_b64,
             const char *timestamp, char signature[64])
{
    mbedtls_mpi B, k, u, x, salt, t, S;
    mbedtls_md_context_t md;
    uint8_t buf[385 + 32], ubuf[33], key[16], digest[32];
    uint8_t *block = NULL;
    size_t n, un, block_len = 0, size = strlen(secret_block_b64);
    int ret;

    mbedtls_mpi *all[] = {&B, &k, &u, &x, &salt, &t, &S};
    for (int i = 0; i < 7; i++) mbedtls_mpi_init(all[i]);
    mbedtls_md_init(&md);

    TRY(mbedtls_mpi_read_string(&B, 16, B_hex));
    TRY(mbedtls_mpi_mod_mpi(&t, &B, &s->N));
    if (mbedtls_mpi_cmp_int(&t, 0) == 0) { ret = MBEDTLS_ERR_MPI_BAD_INPUT_DATA; goto done; }
    TRY(hash_pair(&s->N, &s->g, &k));
    TRY(hash_pair(&s->A, &B, &u));
    if (mbedtls_mpi_cmp_int(&u, 0) == 0) { ret = MBEDTLS_ERR_MPI_BAD_INPUT_DATA; goto done; }

    // x = H(salt | H(pool user ":" password))
    TRY(mbedtls_mpi_read_string(&salt, 16, salt_hex));
    TRY(padded(&salt, buf, 385, &n));
    TRY(md_parts((const char *[]){pool, user, ":", password}, 4, buf + n));
    TRY(mbedtls_md(sha256(), buf, n + 32, digest));
    TRY(mbedtls_mpi_read_binary(&x, digest, 32));

    // S = (B - k g^x) ^ (a + u x) mod N
    TRY(mbedtls_mpi_exp_mod(&t, &s->g, &x, &s->N, NULL));
    TRY(mbedtls_mpi_mul_mpi(&t, &t, &k));
    TRY(mbedtls_mpi_sub_mpi(&t, &B, &t));
    TRY(mbedtls_mpi_mod_mpi(&t, &t, &s->N));
    TRY(mbedtls_mpi_mul_mpi(&x, &x, &u));
    TRY(mbedtls_mpi_add_mpi(&x, &x, &s->a));
    TRY(mbedtls_mpi_exp_mod(&S, &t, &x, &s->N, NULL));

    TRY(padded(&S, buf, 385, &n));
    TRY(padded(&u, ubuf, sizeof ubuf, &un));
    TRY(mbedtls_hkdf(sha256(), ubuf, un, buf, n, (const uint8_t *)"Caldera Derived Key", 19, key, 16));

    block = malloc(size + 1);
    if (!block) { ret = MBEDTLS_ERR_MPI_ALLOC_FAILED; goto done; }
    TRY(mbedtls_base64_decode(block, size + 1, &block_len, (const uint8_t *)secret_block_b64, size));
    TRY(mbedtls_md_setup(&md, sha256(), 1));
    TRY(mbedtls_md_hmac_starts(&md, key, 16));
    TRY(mbedtls_md_hmac_update(&md, (const uint8_t *)pool, strlen(pool)));
    TRY(mbedtls_md_hmac_update(&md, (const uint8_t *)user, strlen(user)));
    TRY(mbedtls_md_hmac_update(&md, block, block_len));
    TRY(mbedtls_md_hmac_update(&md, (const uint8_t *)timestamp, strlen(timestamp)));
    TRY(mbedtls_md_hmac_finish(&md, digest));
    TRY(mbedtls_base64_encode((uint8_t *)signature, 64, &n, digest, 32));
done:
    free(block);
    mbedtls_md_free(&md);
    for (int i = 0; i < 7; i++) mbedtls_mpi_free(all[i]);
    mbedtls_platform_zeroize(buf, sizeof buf);
    mbedtls_platform_zeroize(key, sizeof key);
    return ret;
}

void srp_free(srp_t *s)
{
    mbedtls_mpi_free(&s->N);
    mbedtls_mpi_free(&s->g);
    mbedtls_mpi_free(&s->a);
    mbedtls_mpi_free(&s->A);
}
