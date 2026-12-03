#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "lsp.h"

#define MAX_MESSAGE (4 * 1024 * 1024)
#define MAX_OUTPUT (1024 * 1024)

static void send_message(const char* json) {
    printf("Content-Length: %zu\r\n\r\n%s", strlen(json), json);
    fflush(stdout);
}

static void json_string(const char* text, char* result, size_t capacity) {
    size_t used = 0;
    if (capacity == 0) return;
    for (const unsigned char* p = (const unsigned char*)text; *p && used + 2 < capacity; p++) {
        if (*p == '"' || *p == '\\') {
            result[used++] = '\\';
            result[used++] = (char)*p;
        } else if (*p == '\n') {
            result[used++] = '\\'; result[used++] = 'n';
        } else if (*p == '\r') {
            result[used++] = '\\'; result[used++] = 'r';
        } else if (*p == '\t') {
            result[used++] = '\\'; result[used++] = 't';
        } else if (*p >= 0x20) {
            result[used++] = (char)*p;
        }
    }
    result[used] = '\0';
}

static const char* field_value(const char* json, const char* key) {
    char quoted[128];
    snprintf(quoted, sizeof quoted, "\"%s\"", key);
    const char* p = strstr(json, quoted);
    if (!p) return NULL;
    p = strchr(p + strlen(quoted), ':');
    if (!p) return NULL;
    do { p++; } while (isspace((unsigned char)*p));
    return p;
}

static void copy_id(const char* json, char* result, size_t capacity) {
    const char* value = field_value(json, "id");
    if (!value || capacity == 0) {
        snprintf(result, capacity, "null");
        return;
    }
    size_t length = value[0] == '"' ? strcspn(value + 1, "\"") + 2
                                    : strcspn(value, ",}");
    if (length >= capacity) length = capacity - 1;
    memcpy(result, value, length);
    result[length] = '\0';
}

static char* string_field(const char* json, const char* key) {
    const char* p = field_value(json, key);
    if (!p || *p != '"') return NULL;
    p++;
    size_t capacity = strlen(p) + 1;
    char* value = malloc(capacity);
    if (!value) return NULL;
    size_t used = 0;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) break;
            if (*p == 'n') value[used++] = '\n';
            else if (*p == 'r') value[used++] = '\r';
            else if (*p == 't') value[used++] = '\t';
            else if (*p == 'u' && isxdigit((unsigned char)p[1]) &&
                     isxdigit((unsigned char)p[2]) && isxdigit((unsigned char)p[3]) &&
                     isxdigit((unsigned char)p[4])) {
                value[used++] = '?';
                p += 4;
            } else value[used++] = *p;
        } else value[used++] = *p;
        p++;
    }
    value[used] = '\0';
    return value;
}

static int read_message(char** result) {
    char line[256];
    size_t length = 0;
    while (fgets(line, sizeof line, stdin)) {
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
        if (sscanf(line, "Content-Length: %zu", &length) != 1 &&
            sscanf(line, "content-length: %zu", &length) != 1) continue;
    }
    if (!length || length > MAX_MESSAGE) return 0;
    char* body = malloc(length + 1);
    if (!body) return 0;
    size_t received = fread(body, 1, length, stdin);
    if (received != length) { free(body); return 0; }
    body[length] = '\0';
    *result = body;
    return 1;
}

static int run_check(const char* compiler, const char* text, char* output, size_t capacity) {
    char path[] = "/tmp/nova-lsp-XXXXXX.nv";
    char temporary[] = "/tmp/nova-lsp-XXXXXX";
    int file = mkstemp(temporary);
    if (file < 0) return -1;
    if (fchmod(file, 0600) != 0 || write(file, text, strlen(text)) != (ssize_t)strlen(text)) {
        close(file);
        unlink(temporary);
        return -1;
    }
    close(file);
    snprintf(path, sizeof path, "%s.nv", temporary);
    if (rename(temporary, path) != 0) { unlink(temporary); return -1; }

    int pipes[2];
    if (pipe(pipes) != 0) { unlink(path); return -1; }
    pid_t child = fork();
    if (child == 0) {
        dup2(pipes[1], STDOUT_FILENO);
        close(pipes[0]);
        close(pipes[1]);
        execl(compiler, compiler, "--check", path, (char*)NULL);
        _exit(127);
    }
    close(pipes[1]);
    if (child < 0) { close(pipes[0]); unlink(path); return -1; }

    size_t used = 0;
    char chunk[4096];
    ssize_t count;
    while ((count = read(pipes[0], chunk, sizeof chunk)) > 0) {
        size_t copy = (size_t)count;
        if (copy > capacity - used - 1) copy = capacity - used - 1;
        memcpy(output + used, chunk, copy);
        used += copy;
    }
    output[used] = '\0';
    close(pipes[0]);
    int status = 0;
    waitpid(child, &status, 0);
    unlink(path);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void publish_diagnostics(const char* uri, const char* text, const char* version) {
    char output[MAX_OUTPUT];
    int status = run_check(getenv("NOVA_COMPILER") ? getenv("NOVA_COMPILER") : "./nova",
                           text, output, sizeof output);
    char escaped_uri[MAX_MESSAGE], escaped_message[4096];
    json_string(uri, escaped_uri, sizeof escaped_uri);
    printf("Content-Length: ");
    char body[MAX_OUTPUT];
    int length = snprintf(body, sizeof body,
        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
        "\"params\":{\"uri\":\"%s\",\"diagnostics\":[", escaped_uri);
    int first = 1;
    char* save = NULL;
    for (char* line = strtok_r(output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        const char* marker = strstr(line, "(linea ");
        const char* close = marker ? strchr(marker, ')') : NULL;
        if (!marker || !close) continue;
        char* end = NULL;
        long row = strtol(marker + 7, &end, 10);
        if (end != close || row < 1) continue;
        const char* message = close + (close[1] == ':' ? 3 : 1);
        json_string(message, escaped_message, sizeof escaped_message);
        length += snprintf(body + length, sizeof body - (size_t)length,
            "%s{\"range\":{\"start\":{\"line\":%ld,\"character\":0},"
            "\"end\":{\"line\":%ld,\"character\":1000}},\"severity\":1,"
            "\"source\":\"Nova\",\"message\":\"%s\"}",
            first ? "" : ",", row - 1, row - 1, escaped_message);
        first = 0;
    }
    if (status < 0 || status > 1) {
        const char* error = status == 127 ? "No se pudo iniciar el compilador Nova"
                                          : "Fallo al revisar el documento";
        json_string(error, escaped_message, sizeof escaped_message);
        length += snprintf(body + length, sizeof body - (size_t)length,
            "%s{\"range\":{\"start\":{\"line\":0,\"character\":0},"
            "\"end\":{\"line\":0,\"character\":1}},\"severity\":1,"
            "\"source\":\"Nova\",\"message\":\"%s\"}", first ? "" : ",",
            escaped_message);
    }
    length += snprintf(body + length, sizeof body - (size_t)length,
        "]%s%s}}", version ? ",\"version\":" : "", version ? version : "");
    printf("%d\r\n\r\n", length);
    fwrite(body, 1, (size_t)length, stdout);
    fflush(stdout);
}

int ejecutar_servidor_lsp(const char* compiler) {
    if (!compiler || compiler[0] != '/') {
        fprintf(stderr, "Inicia Nova LSP con una ruta absoluta al ejecutable.\n");
        return 2;
    }
    setenv("NOVA_COMPILER", compiler, 1);
    const char* keywords[] = {
        "variable", "constante", "guardar", "en", "agregar", "quitar", "de",
        "mostrar", "leer", "funcion", "if", "else", "para", "mientras",
        "or", "and", "entero", "decimal", "mensaje", "signo", "veracidad",
        "verdadero", "falso"
    };
    char* json = NULL;
    while (read_message(&json)) {
        char* method = string_field(json, "method");
        char id[64];
        copy_id(json, id, sizeof id);
        if (method && strcmp(method, "initialize") == 0) {
            char response[512];
            snprintf(response, sizeof response,
                "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"capabilities\":"
                "{\"textDocumentSync\":1,\"completionProvider\":{\"resolveProvider\":false}},"
                "\"serverInfo\":{\"name\":\"Nova Language Server\",\"version\":\"0.1.0\"}}}", id);
            send_message(response);
        } else if (method && (strcmp(method, "textDocument/didOpen") == 0 ||
                              strcmp(method, "textDocument/didChange") == 0)) {
            char* uri = string_field(json, "uri");
            char* text = string_field(json, "text");
            char version[32] = "";
            const char* raw_version = field_value(json, "version");
            if (raw_version && isdigit((unsigned char)*raw_version))
                snprintf(version, sizeof version, "%.*s", (int)strcspn(raw_version, ",}"), raw_version);
            if (uri && text) publish_diagnostics(uri, text, version[0] ? version : NULL);
            free(uri);
            free(text);
        } else if (method && strcmp(method, "textDocument/didClose") == 0) {
            char* uri = string_field(json, "uri");
            if (uri) {
                char escaped[4096], response[8192];
                json_string(uri, escaped, sizeof escaped);
                snprintf(response, sizeof response,
                    "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                    "\"params\":{\"uri\":\"%s\",\"diagnostics\":[]}}", escaped);
                send_message(response);
            }
            free(uri);
        } else if (method && strcmp(method, "textDocument/completion") == 0) {
            char response[4096];
            size_t used = (size_t)snprintf(response, sizeof response,
                "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":[", id);
            for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
                used += (size_t)snprintf(response + used, sizeof response - used,
                    "%s{\"label\":\"%s\",\"kind\":14,\"detail\":\"Palabra reservada de Nova\"}",
                    i ? "," : "", keywords[i]);
            snprintf(response + used, sizeof response - used, "]}");
            send_message(response);
        } else if (method && strcmp(method, "shutdown") == 0) {
            char response[128];
            snprintf(response, sizeof response,
                "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":null}", id);
            send_message(response);
        } else if (method && strcmp(method, "exit") == 0) {
            free(method);
            free(json);
            break;
        }
        free(method);
        free(json);
        json = NULL;
    }
    return 0;
}
