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

/* One entry per line, pipe separated:
 *   prompt|answer|wrong_count
 * or, for choice questions (new since v11):
 *   prompt|answer|wrong_count|type|subject|opt1|opt2|opt3|opt4
 * The 3-field form stays valid so old review.ini files keep loading. */
int ml_review_load(MlReviewBook *b, const char *path) {
    ml_review_init(b);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[2048];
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
        char *keyEnd = NULL;
        unsigned long kn = strtoul(key, &keyEnd, 10);
        if (keyEnd == key || *keyEnd != '\0' || kn < 1 || kn > ML_REVIEW_MAX) continue;
        char *fields[9];
        int nf = 0;
        char *p = val;
        fields[nf++] = p;
        while (nf < 9) {
            char *bar = strchr(p, '|');
            if (!bar) break;
            *bar = '\0';
            p = bar + 1;
            fields[nf++] = p;
        }
        if (nf < 2) continue;
        if (b->count >= ML_REVIEW_MAX) continue;
        MlReviewItem *it = &b->items[b->count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->prompt, sizeof(it->prompt), "%s", fields[0]);
        it->answer = (int32_t)strtol(fields[1], NULL, 10);
        it->wrong_count = nf >= 3 ? (uint8_t)(strtoul(fields[2], NULL, 10) & 0xFF) : 1;
        if (it->wrong_count == 0) it->wrong_count = 1;
        if (nf >= 5) {
            it->answer_type = (uint8_t)(strtoul(fields[3], NULL, 10) ? 1 : 0);
            it->subject = (uint8_t)strtoul(fields[4], NULL, 10);
            for (int i = 0; i < 4; i++) {
                const char *opt = (5 + i < nf) ? fields[5 + i] : "";
                snprintf(it->options[i], sizeof(it->options[i]), "%s", opt);
            }
            /* Choice type without choice text cannot be drawn: let the bank
             * resolver recover it instead of silently turning it into a pad. */
            if (it->answer_type == ML_ANSWER_CHOICE && !it->options[0][0])
                it->answer_type = ML_REVIEW_UNKNOWN;
        } else {
            /* Legacy 3-field entry: shape is unknown until resolved. Old builds
             * stored choice answers here too, so defaulting to numeric made a
             * choice question pop up the number pad. */
            it->answer_type = ML_REVIEW_UNKNOWN;
        }
    }
    fclose(f);
    if (b->cursor >= b->count) b->cursor = 0;
    return 0;
}

/* Legacy entries only carry prompt|answer|count. Look each unknown prompt up
 * in the offline bank (questions.txt: prompt|type|answer|opt1|opt2|opt3|opt4)
 * so a choice question is restored with its real type and options instead of
 * being served as a numeric-pad question. Anything still unmatched is a
 * generated math question, which has always been numeric. Returns how many
 * entries were recovered from the bank. */
int ml_review_resolve_bank(MlReviewBook *b, const char *bank_dir) {
    if (!b || !bank_dir || !bank_dir[0]) return 0;
    int unknown = 0;
    for (uint8_t i = 0; i < b->count; i++)
        if (b->items[i].answer_type == ML_REVIEW_UNKNOWN) unknown++;
    int resolved = 0;
    if (unknown > 0) {
        char path[ML_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%squestions.txt", bank_dir);
        if (n > 0 && (size_t)n < sizeof(path)) {
            FILE *f = fopen(path, "r");
            if (f) {
                char line[2048];
                while (unknown > 0 && fgets(line, sizeof(line), f)) {
                    trim(line);
                    if (!line[0]) continue;
                    char *fields[7];
                    int nf = 0;
                    char *p = line;
                    fields[nf++] = p;
                    while (nf < 7) {
                        char *bar = strchr(p, '|');
                        if (!bar) break;
                        *bar = '\0';
                        p = bar + 1;
                        fields[nf++] = p;
                    }
                    if (nf < 3 || !fields[0][0]) continue;
                    for (uint8_t i = 0; i < b->count; i++) {
                        MlReviewItem *it = &b->items[i];
                        if (it->answer_type != ML_REVIEW_UNKNOWN) continue;
                        if (strcmp(it->prompt, fields[0]) != 0) continue;
                        const uint8_t ty = (fields[1][0] == 'n') ? ML_ANSWER_NUMBER
                                                                 : ML_ANSWER_CHOICE;
                        if (ty == ML_ANSWER_CHOICE && (nf < 7 || !fields[3][0])) continue;
                        it->answer = (int32_t)strtol(fields[2], NULL, 10);
                        it->answer_type = ty;
                        if (ty == ML_ANSWER_CHOICE) {
                            for (int k = 0; k < 4; k++)
                                snprintf(it->options[k], sizeof(it->options[k]), "%s",
                                         fields[3 + k]);
                        }
                        unknown--;
                        resolved++;
                        break;
                    }
                }
                fclose(f);
            }
        }
    }
    /* Still unknown: generated math questions from an older build. */
    for (uint8_t i = 0; i < b->count; i++)
        if (b->items[i].answer_type == ML_REVIEW_UNKNOWN)
            b->items[i].answer_type = ML_ANSWER_NUMBER;
    return resolved;
}

static void write_book(FILE *f, const MlReviewBook *b) {
    fprintf(f, "[review]\ncursor=%u\n", (unsigned)b->cursor);
    for (uint8_t i = 0; i < b->count; i++) {
        const MlReviewItem *it = &b->items[i];
        fprintf(f, "%u=%s|%ld|%u", (unsigned)(i + 1), it->prompt,
                (long)it->answer, (unsigned)it->wrong_count);
        if (it->answer_type == ML_ANSWER_CHOICE) {
            fprintf(f, "|1|%u", (unsigned)it->subject);
            for (int k = 0; k < 4; k++) fprintf(f, "|%s", it->options[k]);
        }
        fputc('\n', f);
    }
}

int ml_review_save(const MlReviewBook *b, const char *path) {
    char tmp[ML_PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    write_book(f, b);
    if (fclose(f) != 0) { remove(tmp); return -1; }
    /* sdmc refuses rename() onto an existing file: drop the old one first,
     * then fall back to a direct rewrite so new mistakes are never lost. */
    remove(path);
    if (rename(tmp, path) == 0) return 0;
    remove(tmp);
    f = fopen(path, "w");
    if (!f) return -1;
    write_book(f, b);
    if (fclose(f) != 0) return -1;
    return 0;
}

int ml_review_add(MlReviewBook *b, const MlQuestion *q) {
    if (!b || !q) return -1;
    for (uint8_t i = 0; i < b->count; i++) {
        if (strcmp(b->items[i].prompt, q->prompt) == 0) {
            MlReviewItem *it = &b->items[i];
            if (it->wrong_count < 255) it->wrong_count++;
            /* Refresh the stored shape so old entries gain their choices. */
            it->answer = q->answer;
            it->answer_type = q->answer_type == ML_ANSWER_CHOICE ? ML_ANSWER_CHOICE : ML_ANSWER_NUMBER;
            if (q->subject) it->subject = q->subject;
            for (int k = 0; k < 4; k++)
                snprintf(it->options[k], sizeof(it->options[k]), "%s", q->options[k]);
            return 0;
        }
    }
    if (b->count >= ML_REVIEW_MAX) return -1;
    MlReviewItem *it = &b->items[b->count++];
    memset(it, 0, sizeof(*it));
    snprintf(it->prompt, sizeof(it->prompt), "%s", q->prompt);
    it->answer = q->answer;
    it->wrong_count = 1;
    it->answer_type = q->answer_type == ML_ANSWER_CHOICE ? ML_ANSWER_CHOICE : ML_ANSWER_NUMBER;
    it->subject = q->subject;
    for (int k = 0; k < 4; k++)
        snprintf(it->options[k], sizeof(it->options[k]), "%s", q->options[k]);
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
    /* Never serve an item whose shape is still unknown or a choice item with
     * no option text: that would put the number pad on a choice question. */
    uint8_t idxs[ML_REVIEW_MAX];
    uint8_t valid = 0;
    for (uint8_t k = 0; k < b->count; k++) {
        uint8_t idx = (uint8_t)((b->cursor + k) % b->count);
        const MlReviewItem *it = &b->items[idx];
        if (it->answer_type == ML_REVIEW_UNKNOWN) continue;
        if (it->answer_type == ML_ANSWER_CHOICE && !it->options[0][0]) continue;
        idxs[valid++] = idx;
    }
    if (valid == 0) return 0;
    uint8_t n = max_items < valid ? max_items : valid;
    for (uint8_t i = 0; i < n; i++) {
        const MlReviewItem *it = &b->items[idxs[i]];
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].prompt, sizeof(out[i].prompt), "%s", it->prompt);
        out[i].answer = it->answer;
        out[i].answer_type = it->answer_type;
        out[i].subject = it->subject;
        out[i].grade = grade;
        out[i].kind = 9; /* review item */
        for (int k = 0; k < 4; k++)
            snprintf(out[i].options[k], sizeof(out[i].options[k]), "%s", it->options[k]);
    }
    b->cursor = (uint8_t)((idxs[n - 1] + 1) % b->count);
    return n;
}
