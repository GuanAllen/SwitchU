#include "ml_review.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ml_review_init(MlReviewBook *b) {
    memset(b, 0, sizeof(*b));
}

static void trim(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    size_t n = strlen(p);
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' ||
                     p[n - 1] == '\r' || p[n - 1] == '\n')) p[--n] = '\0';
    if (p != s) memmove(s, p, n + 1);
}

int ml_review_load(MlReviewBook *b, const char *path) {
    ml_review_init(b);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0] == '[' || line[0] == ';' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line, *val = eq + 1;
        trim(key); trim(val);
        if (strcmp(key, "cursor") == 0) {
            b->cursor = (uint8_t)strtoul(val, NULL, 10);
            continue;
        }
        if (key[0] < '1' || key[0] > '9' || key[1] != '\0') continue;
        /* format: prompt|answer|wrong_count */
        char *p1 = strchr(val, '|');
        if (!p1) continue;
        *p1++ = '\0';
        char *p2 = strchr(p1, '|');
        if (!p2) continue;
        *p2++ = '\0';
        if (b->count >= ML_REVIEW_MAX) continue;
        MlReviewItem *it = &b->items[b->count++];
        snprintf(it->prompt, sizeof(it->prompt), "%s", val);
        it->answer = (int32_t)strtol(p1, NULL, 10);
        it->wrong_count = (uint8_t)(strtoul(p2, NULL, 10) & 0xFF);
    }
    fclose(f);
    if (b->cursor >= b->count) b->cursor = 0;
    return 0;
}

int ml_review_save(const MlReviewBook *b, const char *path) {
    char tmp[ML_PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "[review]\ncursor=%u\n", (unsigned)b->cursor);
    for (uint8_t i = 0; i < b->count; i++) {
        const MlReviewItem *it = &b->items[i];
        fprintf(f, "%u=%s|%ld|%u\n", (unsigned)(i + 1), it->prompt,
                (long)it->answer, (unsigned)it->wrong_count);
    }
    if (fclose(f) != 0) { remove(tmp); return -1; }
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

int ml_review_add(MlReviewBook *b, const MlQuestion *q) {
    if (!b || !q) return -1;
    for (uint8_t i = 0; i < b->count; i++) {
        if (strcmp(b->items[i].prompt, q->prompt) == 0) {
            if (b->items[i].wrong_count < 255) b->items[i].wrong_count++;
            return 0;
        }
    }
    if (b->count >= ML_REVIEW_MAX) return -1;
    MlReviewItem *it = &b->items[b->count++];
    snprintf(it->prompt, sizeof(it->prompt), "%s", q->prompt);
    it->answer = q->answer;
    it->wrong_count = 1;
    return 1;
}

int ml_review_master(MlReviewBook *b, const MlQuestion *q) {
    if (!b || !q) return 0;
    for (uint8_t i = 0; i < b->count; i++) {
        if (strcmp(b->items[i].prompt, q->prompt) != 0) continue;
        memmove(&b->items[i], &b->items[i + 1],
                (size_t)(b->count - i - 1) * sizeof(MlReviewItem));
        b->count--;
        if (b->cursor >= b->count) b->cursor = 0;
        return 1;
    }
    return 0;
}

uint8_t ml_review_take(MlReviewBook *b, uint8_t max_items, MlQuestion *out, uint8_t grade) {
    if (!b || !out || b->count == 0) return 0;
    uint8_t n = max_items < b->count ? max_items : b->count;
    for (uint8_t i = 0; i < n; i++) {
        uint8_t idx = (uint8_t)((b->cursor + i) % b->count);
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].prompt, sizeof(out[i].prompt), "%s", b->items[idx].prompt);
        out[i].answer = b->items[idx].answer;
        out[i].grade = grade;
        out[i].kind = 9; /* review item */
    }
    b->cursor = (uint8_t)((b->cursor + n) % b->count);
    return n;
}
