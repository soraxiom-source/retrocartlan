#include "fsutil.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sha256.h"

int mkdirs(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' && p[-1] != ':') {
            *p = 0;
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
    return (mkdir(tmp, 0777) == 0 || errno == EEXIST) ? 0 : -1;
}

void *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    if (!b) return NULL;
    b[n] = 0;
    if (len) *len = (size_t)n;
    return b;
}

int write_file_atomic(const char *path, const void *data, size_t len) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t w = len ? fwrite(data, 1, len, f) : 0;
    int ok = (w == len) && fflush(f) == 0;
    fclose(f);
    if (!ok) {
        remove(tmp);
        return -1;
    }
    remove(path); /* FAT では rename で上書きできないことがある */
    return rename(tmp, path);
}

int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

int64_t file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
}

int copy_file(const char *src, const char *dst) {
    size_t n;
    void *b = read_file(src, &n);
    if (!b) return -1;
    int r = write_file_atomic(dst, b, n);
    free(b);
    return r;
}

int remove_tree(const char *path) {
    DIR *d = opendir(path);
    if (!d) return remove(path);
    struct dirent *e;
    char p[600];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        remove_tree(p);
    }
    closedir(d);
    return rmdir(path);
}

int sha256_file(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Sha256 c;
    sha256_init(&c);
    static unsigned char buf[65536];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&c, buf, k);
    fclose(f);
    unsigned char d[32];
    sha256_final(&c, d);
    sha256_to_hex(d, out);
    return 0;
}

void rclan_log(const char *fmt, ...) {
    char path[300];
    snprintf(path, sizeof path, "%s/log.txt", RCLAN_ROOT);
    FILE *f = fopen(path, "a");
    va_list ap;
    va_start(ap, fmt);
    if (f) {
        time_t t = time(NULL);
        char ts[32];
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
        fprintf(f, "[%s] ", ts);
        vfprintf(f, fmt, ap);
        fputc('\n', f);
        fclose(f);
    }
    va_end(ap);
}
