#include "cognito.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/platform_util.h"
#include "net.h"
#include "srp.h"
#include "text.h"

static const char *TAG = "cognito";

static void replace(char **field, const cJSON *json, const char *name)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(json, name));
    free(*field);
    *field = value ? strdup(value) : NULL;
}

static const char *string(const cJSON *json, const char *name)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(json, name));
    return value ? value : "";
}

// Frees request. On success *answer holds the reply, which the caller frees.
static cognito_result_t call(cognito_t *c, const char *action, cJSON *request, cJSON **answer)
{
    char url[96], target[96], *reply = NULL;
    snprintf(url, sizeof url, "https://cognito-idp.%s.amazonaws.com/", c->backend->region);
    snprintf(target, sizeof target, "AWSCognitoIdentityProviderService.%s", action);
    const char *const headers[][2] = {{"Content-Type", "application/x-amz-json-1.1"}, {"X-Amz-Target", target}};
    cJSON_AddStringToObject(request, "ClientId", c->backend->client_id);
    char *body = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    if (!body) return COGNITO_OFFLINE;
    int status = net_http("POST", url, headers, 2, body, strlen(body), &reply, NULL, 32 * 1024);
    mbedtls_platform_zeroize(body, strlen(body));
    free(body);
    cJSON *json = reply ? cJSON_Parse(reply) : NULL;
    free(reply);
    c->wrong_code = false;
    if (status == 200 && json) {
        *answer = json;
        return COGNITO_OK;
    }
    cognito_result_t result = COGNITO_OFFLINE;
    if (status >= 400 && status < 500 && json) {
        const char *type = string(json, "__type");
        const char *hash = strrchr(type, '#');
        type = hash ? hash + 1 : type;
        const char *message = cJSON_GetObjectItem(json, "message") ? string(json, "message") : string(json, "Message");
        ESP_LOGW(TAG, "%s: %s", action, type);
        text_to_ascii(message, c->error, sizeof c->error);
        c->wrong_code = !strcmp(type, "CodeMismatchException");
        if (!strstr(type, "TooManyRequests")) result = COGNITO_REFUSED;
    } else {
        ESP_LOGW(TAG, "%s: HTTP %d", action, status);
    }
    cJSON_Delete(json);
    return result;
}

static cognito_result_t next(cognito_t *c, cJSON *json)
{
    const cJSON *tokens = cJSON_GetObjectItem(json, "AuthenticationResult");
    const cJSON *details = cJSON_GetObjectItem(json, "ChallengeParameters");
    const char *name = string(json, "ChallengeName");
    cognito_result_t result = COGNITO_OK;
    replace(&c->session, json, "Session");
    if (tokens) {
        c->next = COGNITO_DONE;
        replace(&c->access, tokens, "AccessToken");
        if (cJSON_GetObjectItem(tokens, "RefreshToken")) replace(&c->refresh, tokens, "RefreshToken");
        if (!c->access) result = COGNITO_REFUSED;
    } else if (!strcmp(name, "SOFTWARE_TOKEN_MFA")) {
        c->next = COGNITO_CODE;
    } else if (!strcmp(name, "CUSTOM_CHALLENGE")) {
        c->next = COGNITO_VOICE;
        c->checking = !strcmp(string(details, "state"), "checking");
        c->enrol = !strcmp(string(details, "purpose"), "enrol");
        c->step = atoi(string(details, "step"));
        c->steps = atoi(string(details, "steps"));
        strlcpy(c->digits, string(details, "digits"), sizeof c->digits);
        replace(&c->upload_url, details, "uploadUrl");
    } else {
        snprintf(c->error, sizeof c->error, "Unexpected sign-in step %s", name);
        result = COGNITO_REFUSED;
    }
    cJSON_Delete(json);
    return result;
}

static cognito_result_t respond(cognito_t *c, const char *challenge, const char *const answers[][2], int count)
{
    cJSON *request = cJSON_CreateObject(), *json;
    cJSON_AddStringToObject(request, "ChallengeName", challenge);
    if (c->session) cJSON_AddStringToObject(request, "Session", c->session);
    cJSON *map = cJSON_AddObjectToObject(request, "ChallengeResponses");
    cJSON_AddStringToObject(map, "USERNAME", c->user);
    for (int i = 0; i < count; i++) cJSON_AddStringToObject(map, answers[i][0], answers[i][1]);
    cognito_result_t result = call(c, "RespondToAuthChallenge", request, &json);
    return result == COGNITO_OK ? next(c, json) : result;
}

cognito_result_t cognito_password(cognito_t *c, const char *user, const char *password)
{
    srp_t srp;
    uint8_t secret[128];
    char *A = malloc(SRP_HEX);
    cJSON *json = NULL;
    cognito_result_t result = COGNITO_REFUSED;
    strlcpy(c->error, "The sign-in calculation failed.", sizeof c->error);
    esp_fill_random(secret, sizeof secret);
    int err = srp_begin(&srp, secret, A);
    mbedtls_platform_zeroize(secret, sizeof secret);
    if (!A || err) goto done;

    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "AuthFlow", "CUSTOM_AUTH");
    cJSON *params = cJSON_AddObjectToObject(request, "AuthParameters");
    cJSON_AddStringToObject(params, "USERNAME", user);
    cJSON_AddStringToObject(params, "SRP_A", A);
    cJSON_AddStringToObject(params, "CHALLENGE_NAME", "SRP_A");
    if ((result = call(c, "InitiateAuth", request, &json)) != COGNITO_OK) goto done;

    const cJSON *details = cJSON_GetObjectItem(json, "ChallengeParameters");
    const char *srp_user = string(details, "USER_ID_FOR_SRP");
    strlcpy(c->user, *string(details, "USERNAME") ? string(details, "USERNAME") : srp_user, sizeof c->user);
    replace(&c->session, json, "Session");
    char now[40], signature[64];
    time_t t = time(NULL);
    struct tm utc;
    gmtime_r(&t, &utc);
    strftime(now, sizeof now, "%a %b %e %H:%M:%S UTC %Y", &utc);
    char *gap = strstr(now, "  ");  // Cognito wants single-digit days without padding
    if (gap) memmove(gap, gap + 1, strlen(gap));
    result = COGNITO_REFUSED;
    if (strcmp(string(json, "ChallengeName"), "PASSWORD_VERIFIER") ||
        srp_sign(&srp, strchr(c->backend->pool_id, '_') + 1, srp_user, password, string(details, "SALT"),
                 string(details, "SRP_B"), string(details, "SECRET_BLOCK"), now, signature)) goto done;
    const char *const answers[][2] = {
        {"PASSWORD_CLAIM_SECRET_BLOCK", string(details, "SECRET_BLOCK")},
        {"PASSWORD_CLAIM_SIGNATURE", signature},
        {"TIMESTAMP", now},
    };
    result = respond(c, "PASSWORD_VERIFIER", answers, 3);
done:
    cJSON_Delete(json);
    free(A);
    srp_free(&srp);
    return result;
}

cognito_result_t cognito_code(cognito_t *c, const char *code)
{
    const char *const answers[][2] = {{"SOFTWARE_TOKEN_MFA_CODE", code}};
    return respond(c, "SOFTWARE_TOKEN_MFA", answers, 1);
}

cognito_result_t cognito_voice_done(cognito_t *c)
{
    const char *const answers[][2] = {{"ANSWER", "done"}};
    return respond(c, "CUSTOM_CHALLENGE", answers, 1);
}

cognito_result_t cognito_refresh(cognito_t *c, const char *refresh)
{
    cJSON *request = cJSON_CreateObject(), *json;
    cJSON_AddStringToObject(request, "AuthFlow", "REFRESH_TOKEN_AUTH");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(request, "AuthParameters"), "REFRESH_TOKEN", refresh);
    cognito_result_t result = call(c, "InitiateAuth", request, &json);
    return result == COGNITO_OK ? next(c, json) : result;
}

void cognito_free(cognito_t *c)
{
    char **secrets[] = {&c->session, &c->access, &c->refresh, &c->upload_url};
    for (int i = 0; i < 4; i++) {
        if (*secrets[i]) mbedtls_platform_zeroize(*secrets[i], strlen(*secrets[i]));
        free(*secrets[i]);
        *secrets[i] = NULL;
    }
}
