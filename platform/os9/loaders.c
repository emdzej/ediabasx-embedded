/* OS-9 (NavX on the BMW MK4 nav) file-backed loaders for SGBD variant
   resolution (GRP→PRG) and external table files (tabsetex). The context
   is the ECU directory. Names come in any case (a group's variant in
   lower case) and the files may be in another (a disc's), so the name is
   tried as given, then in upper and lower case. */

#include "ediabasx/vm.h"
#include "ediabasx/prg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *open_any_case(const char *path) {
    FILE *f = fopen(path, "r");
    char b[256];
    size_t n = strlen(path);
    if (f || n >= sizeof(b)) return f;
    const char *slash = strrchr(path, '/');
    size_t name = slash ? (size_t)(slash - path) + 1 : 0;
    /* upper, lower; then with '-' and ' ' as '_' (an ISO 9660 disc's names) */
    int iso = (strchr(path, '-') || strchr(path, ' '));
    for (int k = 0; k < (iso ? 4 : 2) && !f; k++) {
        memcpy(b, path, n + 1);
        for (char *p = b + name; *p; p++) {
            if ((k & 1) == 0 && *p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            if ((k & 1) == 1 && *p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
            if (k >= 2 && (*p == '-' || *p == ' ')) *p = '_';
        }
        f = fopen(b, "r");
    }
    return f;
}

static uint8_t *read_whole_file(const char *path, size_t *out_len) {
    FILE *f = open_any_case(path);
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(buf); return NULL; }
    *out_len = (size_t)n;
    return buf;
}

static edxn_error_t load_prg_from_dir(const char *dir, const char *filename,
                                       edxn_prg_t **out_prg, uint8_t **out_bytes) {
    char full[256];
    snprintf(full, sizeof(full), "%s/%s", dir, filename);
    size_t len = 0;
    uint8_t *data = read_whole_file(full, &len);
    if (!data) return EDXN_ERR_FILE_IO;

    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(edxn_prg_t));
    if (!prg) { free(data); return EDXN_ERR_NOMEM; }

    edxn_error_t err = edxn_prg_parse(prg, data, len);
    if (err != EDXN_OK) {
        free(prg);
        free(data);
        return err;
    }
    *out_prg = prg;
    *out_bytes = data;
    return EDXN_OK;
}

edxn_error_t edxn_vm_os9_sgbd_loader(void *ctx, const char *variant_name,
                                      edxn_prg_t **out_prg, uint8_t **out_bytes) {
    const char *ecu_dir = (const char *)ctx;
    if (!ecu_dir || !variant_name) return EDXN_ERR_FILE_IO;
    char filename[64];
    snprintf(filename, sizeof(filename), "%s.prg", variant_name);
    return load_prg_from_dir(ecu_dir, filename, out_prg, out_bytes);
}

edxn_error_t edxn_vm_os9_table_loader(void *ctx, const char *file_name,
                                       edxn_prg_t **out_prg, uint8_t **out_bytes) {
    const char *ecu_dir = (const char *)ctx;
    if (!ecu_dir || !file_name) return EDXN_ERR_FILE_IO;
    char name[64];
    snprintf(name, sizeof(name), "%s", file_name);
    if (strchr(name, '.') == NULL && strlen(name) + 4 < sizeof(name)) strcat(name, ".prg");
    return load_prg_from_dir(ecu_dir, name, out_prg, out_bytes);
}

edxn_sgbd_loader_fn edxn_vm_os9_sgbd_loader_fn = edxn_vm_os9_sgbd_loader;
edxn_table_loader_fn edxn_vm_os9_table_loader_fn = edxn_vm_os9_table_loader;
