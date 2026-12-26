#include "ml_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Deterministic PRNG (xorshift32) ---------------- */

uint32_t ml_rng_next(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static uint32_t mix_seed(uint32_t seed, uint32_t seq) {
    uint32_t s = seed ^ (seq * 0x9E3779B9u) ^ 0x85EBCA6Bu;
    return ml_rng_next(&s);
}

static int32_t rand_range(uint32_t *s, int32_t lo, int32_t hi) {
    if (hi <= lo) return lo;
    uint32_t r = ml_rng_next(s);
    return lo + (int32_t)(r % (uint32_t)(hi - lo + 1));
}

/* ---------------- Config ---------------- */

void ml_config_default(MlConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = 1;       /* fail-closed default */
    cfg->grade = 1;         /* 7-year-old default: within 20 add/sub */
    cfg->pause_on_sleep = 1;
    cfg->lock_on_wake = 1;
    cfg->questions_per_unlock = 10;     /* 10 questions per challenge */
    cfg->min_correct_to_play = 7;       /* 7 correct -> 20 min baseline */
    cfg->bonus_minutes_per_correct = 3; /* +3 min for each extra correct */
    cfg->wrong_penalty_minutes = 0;     /* mistakes go to review book, no deduction */
    cfg->play_minutes = 20;
    cfg->question_timeout_sec = 0;      /* no timer, take your time */
    cfg->stars_per_day_cap = 20;
    cfg->pet_unlock_all = 0;
    cfg->pet_species = 0;
    cfg->subject_mask = 0x0Fu; /* math + chinese + english + science */
    cfg->seed = 20261223u;
    cfg->passcode_hash = 0;
}

static void trim(char *s) {
    char *start = s;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') start++;
    size_t len = strlen(start);
    while (len > 0 && (start[len-1] == ' ' || start[len-1] == '\t' ||
                       start[len-1] == '\r' || start[len-1] == '\n')) start[--len] = '\0';
    if (start != s) memmove(s, start, len + 1);
}

static int parse_u32(const char *v, uint32_t *out) {
    if (!v || !*v) return -1;
    char *end = NULL;
    unsigned long n = strtoul(v, &end, 10);
    if (!end || *end != '\0') return -1;
    *out = (uint32_t)n;
    return 0;
}

int ml_config_load(MlConfig *cfg, const char *ini_path) {
    ml_config_default(cfg);
    FILE *f = fopen(ini_path, "r");
    if (!f) return -1;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line, *val = eq + 1;
        trim(key); trim(val);
        /* strip inline comments */
        char *c = strchr(val, ';');
        if (c) { *c = '\0'; trim(val); }
        uint32_t n = 0;
        int bool_val = -1;
        if (strcmp(val, "true") == 0 || strcmp(val, "yes") == 0) bool_val = 1;
        else if (strcmp(val, "false") == 0 || strcmp(val, "no") == 0) bool_val = 0;
        if (parse_u32(val, &n) != 0) {
            if (bool_val >= 0) {
                if (strcmp(key, "enabled") == 0) cfg->enabled = (uint8_t)bool_val;
                else if (strcmp(key, "pause_on_sleep") == 0) cfg->pause_on_sleep = (uint8_t)bool_val;
                else if (strcmp(key, "lock_on_wake") == 0) cfg->lock_on_wake = (uint8_t)bool_val;
                else if (strcmp(key, "pet_unlock_all") == 0) cfg->pet_unlock_all = (uint8_t)bool_val;
            }
            continue;
        }
        if (strcmp(key, "enabled") == 0) {
            if (bool_val >= 0) cfg->enabled = (uint8_t)bool_val;
            else cfg->enabled = n ? 1 : 0;
        }
        else if (strcmp(key, "lock_on_wake") == 0) {
            if (bool_val >= 0) cfg->lock_on_wake = (uint8_t)bool_val;
            else cfg->lock_on_wake = n ? 1 : 0;
        }
        else if (strcmp(key, "grade") == 0) cfg->grade = (uint8_t)(n > 6 ? 6 : n);
        else if (strcmp(key, "pause_on_sleep") == 0) cfg->pause_on_sleep = n ? 1 : 0;
        else if (strcmp(key, "questions_per_unlock") == 0) {
            cfg->questions_per_unlock = (uint8_t)(n < 1 ? 1 : (n > 10 ? 10 : n));
        } else if (strcmp(key, "min_correct_to_play") == 0) {
            cfg->min_correct_to_play = (uint8_t)(n < 1 ? 1 : (n > 10 ? 10 : n));
        } else if (strcmp(key, "bonus_minutes_per_correct") == 0) {
            cfg->bonus_minutes_per_correct = (uint8_t)(n > 15 ? 15 : n);
        } else if (strcmp(key, "wrong_penalty_minutes") == 0) {
            cfg->wrong_penalty_minutes = (uint8_t)(n > 30 ? 30 : n);
        } else if (strcmp(key, "play_minutes") == 0) {
            cfg->play_minutes = (uint16_t)(n < 1 ? 1 : (n > 240 ? 240 : n));
        }         else if (strcmp(key, "question_timeout_sec") == 0) {
            cfg->question_timeout_sec = (uint16_t)(n > 300 ? 300 : n);
        } else if (strcmp(key, "stars_per_day_cap") == 0) {
            cfg->stars_per_day_cap = (uint8_t)(n < 1 ? 1 : (n > 30 ? 30 : n));
        } else if (strcmp(key, "pet_unlock_all") == 0) {
            if (bool_val >= 0) cfg->pet_unlock_all = (uint8_t)bool_val;
            else cfg->pet_unlock_all = n ? 1 : 0;
        } else if (strcmp(key, "pet_species") == 0) {
            cfg->pet_species = (uint8_t)(n > 21 ? 21 : n);
        } else if (strcmp(key, "subject_mask") == 0) {
            cfg->subject_mask = (uint8_t)(n & 0x0Fu);
        }         else if (strcmp(key, "seed") == 0) cfg->seed = n;
        else if (strcmp(key, "passcode_hash") == 0) cfg->passcode_hash = n;
    }
    fclose(f);
    if (cfg->min_correct_to_play > cfg->questions_per_unlock)
        cfg->min_correct_to_play = cfg->questions_per_unlock;
    return 0;
}

static void write_config(FILE *f, const MlConfig *cfg) {
    fprintf(f, "[general]\n"
               "enabled=%s\n"
               "grade=%u\n"
               "pause_on_sleep=%s\n"
               "lock_on_wake=%s\n\n"
               "[play]\n"
               "play_minutes=%u\n"
               "questions_per_unlock=%u\n"
               "min_correct_to_play=%u\n"
               "bonus_minutes_per_correct=%u\n"
               "wrong_penalty_minutes=%u\n"
               "question_timeout_sec=%u\n\n"
               "[reward]\n"
               "stars_per_day_cap=%u\n"
               "pet_unlock_all=%s\n"
               "pet_species=%u\n\n"
               "[curriculum]\n"
               "subject_mask=%u\n\n"
               "[parent]\n"
               "passcode_hash=%u\n"
               "seed=%u\n",
            cfg->enabled ? "true" : "false", (unsigned)cfg->grade,
            cfg->pause_on_sleep ? "true" : "false",
            cfg->lock_on_wake ? "true" : "false",
            (unsigned)cfg->play_minutes, (unsigned)cfg->questions_per_unlock,
            (unsigned)cfg->min_correct_to_play, (unsigned)cfg->bonus_minutes_per_correct,
            (unsigned)cfg->wrong_penalty_minutes, (unsigned)cfg->question_timeout_sec,
            (unsigned)cfg->stars_per_day_cap, cfg->pet_unlock_all ? "true" : "false",
            (unsigned)cfg->pet_species, (unsigned)cfg->subject_mask,
            (unsigned)cfg->passcode_hash, (unsigned)cfg->seed);
}

int ml_config_save(const MlConfig *cfg, const char *ini_path) {
    char tmp[ML_PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", ini_path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    write_config(f, cfg);
    if (fclose(f) != 0) { remove(tmp); return -1; }
    /* sdmc refuses rename() onto an existing file: drop the old file first,
     * then rewrite in place if the rename still fails. */
    remove(ini_path);
    if (rename(tmp, ini_path) == 0) return 0;
    remove(tmp);
    f = fopen(ini_path, "w");
    if (!f) return -1;
    write_config(f, cfg);
    if (fclose(f) != 0) return -1;
    return 0;
}

uint32_t ml_config_hash_passcode(const char *digits) {
    uint32_t h = 2166136261u;
    if (!digits) return 0;
    for (const unsigned char *p = (const unsigned char *)digits; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

/* ---------------- Question generator ---------------- */

static void ml_generate_with_seed(MlQuestion *q, const MlConfig *cfg, uint32_t seq, uint32_t salt) {
    memset(q, 0, sizeof(*q));
    q->subject = ML_SUBJECT_MATH;
    q->answer_type = ML_ANSWER_NUMBER;
    uint32_t s = mix_seed(cfg->seed ^ salt, seq);
    uint8_t grade = cfg->grade;
    if (grade == 0) grade = (uint8_t)(1 + (rand_range(&s, 0, 5)));
    q->grade = grade;
    int32_t a, b, c, d, x;
    switch (grade) {
    case 1: /* within 20, addition / subtraction */
        q->kind = (uint8_t)rand_range(&s, 0, 1);
        if (q->kind == 0) {
            a = rand_range(&s, 1, 18); b = rand_range(&s, 1, 20 - a);
            snprintf(q->prompt, sizeof(q->prompt), "%d + %d = ?", a, b);
            q->answer = a + b;
        } else {
            a = rand_range(&s, 2, 20); b = rand_range(&s, 1, a);
            snprintf(q->prompt, sizeof(q->prompt), "%d - %d = ?", a, b);
            q->answer = a - b;
        }
        break;
    case 2: /* within 100, add / sub / mixed */
        q->kind = (uint8_t)rand_range(&s, 0, 2);
        if (q->kind == 0) {
            a = rand_range(&s, 10, 80); b = rand_range(&s, 5, 100 - a);
            snprintf(q->prompt, sizeof(q->prompt), "%d + %d = ?", a, b);
            q->answer = a + b;
        } else if (q->kind == 1) {
            a = rand_range(&s, 20, 100); b = rand_range(&s, 5, a);
            snprintf(q->prompt, sizeof(q->prompt), "%d - %d = ?", a, b);
            q->answer = a - b;
        } else {
            a = rand_range(&s, 20, 70); b = rand_range(&s, 5, 30); c = rand_range(&s, 1, a + b - 1);
            snprintf(q->prompt, sizeof(q->prompt), "%d + %d - %d = ?", a, b, c);
            q->answer = a + b - c;
        }
        break;
    case 3: /* 2-digit x 1-digit, exact division, mixed */
        q->kind = (uint8_t)rand_range(&s, 0, 2);
        if (q->kind == 0) {
            a = rand_range(&s, 11, 99); b = rand_range(&s, 2, 9);
            snprintf(q->prompt, sizeof(q->prompt), "%d x %d = ?", a, b);
            q->answer = a * b;
        } else if (q->kind == 1) {
            b = rand_range(&s, 2, 9); q->answer = rand_range(&s, 3, 45);
            a = b * q->answer;
            snprintf(q->prompt, sizeof(q->prompt), "%d / %d = ?", a, b);
        } else {
            a = rand_range(&s, 2, 9); b = rand_range(&s, 10, 60); c = rand_range(&s, 5, 40);
            snprintf(q->prompt, sizeof(q->prompt), "%d + %d x %d = ?", c, a, b);
            q->answer = c + a * b;
        }
        break;
    case 4: /* 2-digit x 2-digit, division, brackets, units */
        q->kind = (uint8_t)rand_range(&s, 0, 3);
        if (q->kind == 0) {
            a = rand_range(&s, 12, 49); b = rand_range(&s, 11, 29);
            snprintf(q->prompt, sizeof(q->prompt), "%d x %d = ?", a, b);
            q->answer = a * b;
        } else if (q->kind == 1) {
            b = rand_range(&s, 3, 12); q->answer = rand_range(&s, 11, 60);
            a = b * q->answer;
            snprintf(q->prompt, sizeof(q->prompt), "%d / %d = ?", a, b);
        } else if (q->kind == 2) {
            a = rand_range(&s, 10, 40); b = rand_range(&s, 5, 30); c = rand_range(&s, 2, 9);
            snprintf(q->prompt, sizeof(q->prompt), "(%d + %d) x %d = ?", a, b, c);
            q->answer = (a + b) * c;
        } else {
            a = rand_range(&s, 2, 25); b = rand_range(&s, 2, 9);
            snprintf(q->prompt, sizeof(q->prompt), "%d m + %d cm = ? cm", a, b * 100);
            q->answer = a * 100 + b * 100;
        }
        break;
    case 5: /* decimals with integer result, linear equation, mixed */
        q->kind = (uint8_t)rand_range(&s, 0, 2);
        if (q->kind == 0) {
            a = rand_range(&s, 5, 45) * 5; /* 2.5 .. 22.5 in tenths */
            b = rand_range(&s, 2, 8) * 2;  /* even multiplier -> integer result */
            snprintf(q->prompt, sizeof(q->prompt), "%.1f x %d = ?", a / 10.0, b);
            q->answer = (int32_t)((a * b) / 10);
        } else if (q->kind == 1) {
            x = rand_range(&s, 2, 25); a = rand_range(&s, 2, 9); b = rand_range(&s, 3, 40);
            snprintf(q->prompt, sizeof(q->prompt), "%dx + %d = %d, x = ?", a, b, a * x + b);
            q->answer = x;
        } else {
            a = rand_range(&s, 3, 20); c = rand_range(&s, 2, 15);
            snprintf(q->prompt, sizeof(q->prompt), "%d / 2 + %d = ?", a * 2, c);
            q->answer = a + c;
        }
        break;
    default: /* grade 6: fraction sum, percent, equation, word problem */
        q->kind = (uint8_t)rand_range(&s, 0, 3);
        if (q->kind == 0) {
            d = rand_range(&s, 3, 12); a = rand_range(&s, 1, d - 1); c = rand_range(&s, 1, d - 1);
            snprintf(q->prompt, sizeof(q->prompt), "%d/%d + %d/%d = ? (numerator)", a, d, c, d);
            q->answer = a + c;
        } else if (q->kind == 1) {
            static const int pct[] = {10, 20, 25, 50};
            int p = pct[rand_range(&s, 0, 3)];
            int step = 100 / p;
            int N = step * rand_range(&s, 2, 20);
            snprintf(q->prompt, sizeof(q->prompt), "%d%% of %d = ?", p, N);
            q->answer = (p * N) / 100;
        } else if (q->kind == 2) {
            a = rand_range(&s, 2, 9); b = rand_range(&s, 3, 30);
            x = b + rand_range(&s, 2, 20);
            snprintf(q->prompt, sizeof(q->prompt), "%d(x - %d) = %d, x = ?", a, b, a * (x - b));
            q->answer = x;
        } else {
            a = rand_range(&s, 40, 200); b = rand_range(&s, 5, 30); c = rand_range(&s, 2, 6);
            snprintf(q->prompt, sizeof(q->prompt), "Book %d pages, read %d/day for %d days, left = ?",
                     a + b * c, b, c);
            q->answer = a;
        }
        break;
    }
}

void ml_question_generate(MlQuestion *q, const MlConfig *cfg, uint32_t seq) {
    ml_generate_with_seed(q, cfg, seq, 0);
    if (seq > 0) {
        MlQuestion prev;
        ml_generate_with_seed(&prev, cfg, seq - 1,
                              (seq > 1) ? 0u : 0u);
        for (uint32_t salt = 1; salt <= 4 && strcmp(q->prompt, prev.prompt) == 0; salt++) {
            ml_generate_with_seed(q, cfg, seq, salt * 0x45D9F3Bu);
        }
    }
}

/* ---------------- Multi-subject read-only offline bank ----------------
 * questions.idx : one line per record -> "offset|subject|grade|qid|type"
 * questions.txt : UTF-8 line at that offset -> "prompt|answer|opt1|opt2|opt3|opt4"
 * type 'c' = 4-choice (answer 1..4), 'n' = numeric answer.
 * Zero malloc, O(1) fseek; NAS exports both files for manual SD card copy.
 */
static int split_fields(char *line, char *fields[], int max) {
    int n = 0;
    size_t len = strlen(line);
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    char *p = line;
    while (n < max) {
        fields[n++] = p;
        char *bar = strchr(p, '|');
        if (!bar) break;
        *bar = '\0';
        p = bar + 1;
    }
    return n;
}

static uint32_t parse_u32_def(const char *s, uint32_t def) {
    if (!s || !*s) return def;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    return (end && *end == '\0') ? (uint32_t)v : def;
}

const char *ml_subject_name(uint8_t subject) {
    switch (subject) {
    case ML_SUBJECT_MATH:    return "数学";
    case ML_SUBJECT_CHINESE: return "语文";
    case ML_SUBJECT_ENGLISH: return "英语";
    case ML_SUBJECT_SCIENCE: return "百科";
    default:                 return "综合";
    }
}

uint8_t ml_subject_for_seq(const MlConfig *cfg, uint32_t seq) {
    uint8_t active[ML_SUBJECT_MAX], n = 0;
    uint8_t mask = (cfg && cfg->subject_mask) ? cfg->subject_mask : 1u;
    for (uint8_t s = 1; s <= ML_SUBJECT_MAX; s++)
        if (mask & (1u << (s - 1))) active[n++] = s;
    if (!n) return ML_SUBJECT_MATH;
    uint32_t offset = cfg ? cfg->seed : 0u;
    return active[(seq + offset) % n];
}

static int parse_idx_line(char *line, long *offset, uint8_t *sub, uint8_t *grade,
                          uint16_t *qid, uint8_t *qtype) {
    char *f[5];
    if (split_fields(line, f, 5) < 5) return -1;
    *offset = (long)parse_u32_def(f[0], 0);
    *sub = (uint8_t)parse_u32_def(f[1], 0);
    *grade = (uint8_t)parse_u32_def(f[2], 0);
    *qid = (uint16_t)parse_u32_def(f[3], 0);
    *qtype = (uint8_t)f[4][0];
    return 0;
}

int ml_bank_load(MlQuestion *q, const char *bank_dir, uint8_t subject,
                 uint32_t pick, uint8_t max_grade) {
    if (!q || !bank_dir || !bank_dir[0]) return -1;
    char idx_path[ML_PATH_MAX], txt_path[ML_PATH_MAX];
    int n1 = snprintf(idx_path, sizeof(idx_path), "%squestions.idx", bank_dir);
    int n2 = snprintf(txt_path, sizeof(txt_path), "%squestions.txt", bank_dir);
    if (n1 < 0 || (size_t)n1 >= sizeof(idx_path) || n2 < 0 || (size_t)n2 >= sizeof(txt_path)) return -1;
    FILE *idx = fopen(idx_path, "r");
    if (!idx) return -1;
    char line[256];
    long offset = -1;
    uint16_t qid = 0;
    uint8_t grade = 0, qtype = 'c', sub = 0;
    uint32_t count = 0;
    while (fgets(line, sizeof(line), idx)) {
        if (parse_idx_line(line, &offset, &sub, &grade, &qid, &qtype) != 0) continue;
        if (sub != subject) continue;
        if (max_grade > 0 && grade > max_grade && grade != 0) continue;
        count++;
    }
    if (count == 0) { fclose(idx); return -1; }
    uint32_t want = pick % count;
    rewind(idx);
    uint32_t seen = 0;
    offset = -1;
    while (fgets(line, sizeof(line), idx)) {
        if (parse_idx_line(line, &offset, &sub, &grade, &qid, &qtype) != 0) continue;
        if (sub != subject) continue;
        if (max_grade > 0 && grade > max_grade && grade != 0) continue;
        if (seen == want) break;
        seen++;
        offset = -1;
    }
    fclose(idx);
    if (offset < 0) return -1;
    FILE *txt = fopen(txt_path, "r");
    if (!txt) return -1;
    if (fseek(txt, offset, SEEK_SET) != 0) { fclose(txt); return -1; }
    char buf[2048]; /* max line: 512 prompt + 4x128 options + separators */
    if (!fgets(buf, sizeof(buf), txt)) { fclose(txt); return -1; }
    fclose(txt);
    char *f[7];
    if (split_fields(buf, f, 7) < 7) return -1;
    memset(q, 0, sizeof(*q));
    snprintf(q->prompt, sizeof(q->prompt), "%s", f[0]);
    q->subject = subject;
    q->grade = grade;
    q->qid = qid;
    q->kind = subject;
    /* txt line: prompt|type|answer|opt1|opt2|opt3|opt4 */
    (void)qtype;
    q->answer_type = (f[1][0] == 'n') ? ML_ANSWER_NUMBER : ML_ANSWER_CHOICE;
    q->answer = (int32_t)parse_u32_def(f[2], 0);
    for (int i = 0; i < 4; i++)
        snprintf(q->options[i], sizeof(q->options[i]), "%s", f[3 + i]);
    return q->prompt[0] ? 0 : -1;
}

void ml_question_for_app(MlQuestion *q, const MlConfig *cfg, const MlRuntime *rt,
                         const char *bank_dir) {
    memset(q, 0, sizeof(*q));
    uint32_t answered = rt ? (rt->correct + rt->wrong) : 0;
    if (rt && answered < rt->review_slot_count) {
        *q = rt->review_slots[answered];
        return;
    }
    uint32_t seq = rt ? rt->seq : 0;
    uint8_t subject = ml_subject_for_seq(cfg, seq);
    uint8_t gentle = (rt && rt->grade_override >= 1) ? rt->grade_override : 0;
    uint32_t pick = mix_seed(cfg->seed ^ ((uint32_t)subject * 0x9E3779B9u), seq);
    int loaded = 0;
    if (subject == ML_SUBJECT_MATH) {
        MlConfig use = *cfg;
        if (gentle) use.grade = gentle;
        ml_question_generate(q, &use, seq);
        loaded = 1;
    } else if (bank_dir && bank_dir[0]) {
        uint8_t max_grade = gentle ? gentle : cfg->grade;
        for (uint32_t attempt = 0; attempt < 6; attempt++) {
            if (ml_bank_load(q, bank_dir, subject, pick + attempt, max_grade) == 0) {
                loaded = 1;
                break;
            }
        }
        if (!loaded && max_grade > 0) {
            for (uint32_t attempt = 0; attempt < 6; attempt++) {
                if (ml_bank_load(q, bank_dir, subject, pick + attempt, 0) == 0) { loaded = 1; break; }
            }
        }
    }
    if (!loaded) {
        /* Missing bank must never stall the lock: fall back to offline math. */
        ml_question_generate(q, cfg, seq);
        return;
    }
    if (rt && rt->last_prompt[0] && strcmp(q->prompt, rt->last_prompt) == 0) {
        if (q->subject == ML_SUBJECT_MATH) {
            ml_question_generate(q, cfg, seq ^ 0x5A5A5A5Au);
        } else if (bank_dir && bank_dir[0]) {
            MlQuestion alt;
            if (ml_bank_load(&alt, bank_dir, q->subject, pick + 7, 0) == 0 &&
                strcmp(alt.prompt, q->prompt) != 0) *q = alt;
        }
    }
}

void ml_question_for_runtime(MlQuestion *q, const MlConfig *cfg, const MlRuntime *rt) {
    ml_question_for_app(q, cfg, rt, NULL);
}

int ml_answer_check(const MlQuestion *q, int32_t input) {
    if (!q) return 0;
    if (q->answer_type == ML_ANSWER_CHOICE)
        return (input >= 1 && input <= 4 && input == q->answer) ? 1 : 0;
    return q->answer == input ? 1 : 0;
}

/* ---------------- State machine ---------------- */

static uint64_t question_deadline(const MlConfig *cfg, uint64_t now_ns) {
    if (cfg->question_timeout_sec == 0) return 0;
    return now_ns + (uint64_t)cfg->question_timeout_sec * ML_NS_PER_SEC;
}

void ml_runtime_reset(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    memset(rt, 0, sizeof(*rt));
    /* Fail-closed: unless the parent master switch is explicitly off, boot locked. */
    rt->state = cfg->enabled ? ML_LOCKED : ML_PLAYING;
    rt->play_deadline_ns = now_ns + (uint64_t)cfg->play_minutes * 60ULL * ML_NS_PER_SEC;
}

uint64_t ml_play_remaining_ns(const MlRuntime *rt, uint64_t now_ns) {
    if (rt->state != ML_PLAYING) return 0;
    if (rt->paused) return rt->paused_remain_ns;
    return rt->play_deadline_ns > now_ns ? rt->play_deadline_ns - now_ns : 0;
}

bool ml_focus_decide(const MlRuntime *rt) {
    return rt->state != ML_PLAYING;
}

uint16_t ml_play_minutes_for_correct(const MlConfig *cfg, uint32_t correct) {
    if (correct < cfg->min_correct_to_play) return 0;
    uint32_t mins = (uint32_t)cfg->play_minutes
                  + (correct - cfg->min_correct_to_play) * (uint32_t)cfg->bonus_minutes_per_correct;
    return (uint16_t)(mins > 240 ? 240 : mins);
}

void ml_welcome_begin(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    (void)cfg; (void)now_ns;
    if (rt->state != ML_LOCKED) return;
    rt->state = ML_WELCOME;
}

void ml_challenge_begin(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    if (rt->state != ML_LOCKED && rt->state != ML_WELCOME) return;
    rt->state = ML_CHALLENGING;
    rt->correct = 0;
    rt->wrong = 0;
    rt->review_slot_count = 0;
    rt->question_deadline_ns = question_deadline(cfg, now_ns);
    rt->streak_wrong = 0;
    rt->grade_override = 0;
}

void ml_parent_open(MlRuntime *rt) {
    if (rt->state == ML_WELCOME || rt->state == ML_CHALLENGING) rt->state = ML_PARENT;
}

void ml_parent_close(MlRuntime *rt) {
    if (rt->state == ML_PARENT) rt->state = ML_WELCOME;
}

static void next_question(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    rt->seq++;
    rt->question_deadline_ns = question_deadline(cfg, now_ns);
    (void)cfg;
}

/* Called after every answered question (correct or wrong, including timeouts). */
static int ml_settle_if_done(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns, int *unlocked) {
    if (rt->correct + rt->wrong < cfg->questions_per_unlock) return 0;
    uint16_t base = ml_play_minutes_for_correct(cfg, rt->correct);
    if (base > 0) {
        uint32_t penalty_min = rt->wrong * (uint32_t)cfg->wrong_penalty_minutes;
        uint32_t granted = base > penalty_min ? base - penalty_min : 1;
        rt->state = ML_PLAYING;
        rt->play_deadline_ns = now_ns + (uint64_t)granted * 60ULL * ML_NS_PER_SEC;
        rt->question_deadline_ns = 0;
        if (unlocked) *unlocked = 1;
    } else {
        /* Below the gentle threshold: restart from the welcome card, no penalty. */
        rt->state = ML_LOCKED;
        rt->correct = 0;
        rt->wrong = 0;
        rt->question_deadline_ns = 0;
    }
    return 1;
}

static void ml_after_wrong(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns, int *unlocked) {
    rt->wrong++;
    rt->streak_wrong++;
    /* 3 consecutive wrongs -> gently step down one grade for this challenge only.
     * Mistakes go into the review book; no penalty, no star loss, no lockout. */
    if (rt->streak_wrong >= 3 && rt->grade_override == 0)
        rt->grade_override = (uint8_t)(cfg->grade > 1 ? cfg->grade - 1 : 1);
    if (!ml_settle_if_done(rt, cfg, now_ns, unlocked))
        next_question(rt, cfg, now_ns);
}

/* Returns 1 if state changed. */
int ml_state_tick(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    if (!cfg->enabled) {
        if (rt->state != ML_PLAYING) {
            rt->state = ML_PLAYING;
            rt->question_deadline_ns = 0;
            rt->play_deadline_ns = now_ns + (uint64_t)cfg->play_minutes * 60ULL * ML_NS_PER_SEC;
            return 1;
        }
        return 0;
    }
    if (rt->state == ML_PLAYING) {
        if (!rt->paused && now_ns >= rt->play_deadline_ns) {
            rt->state = ML_LOCKED;
            rt->correct = 0;
            rt->wrong = 0;
            rt->question_deadline_ns = 0;
            return 1;
        }
        return 0;
    }
    if (rt->state == ML_CHALLENGING && rt->question_deadline_ns != 0 &&
        now_ns >= rt->question_deadline_ns) {
        /* timeout counts as a wrong answer */
        ml_after_wrong(rt, cfg, now_ns, NULL);
        return 1;
    }
    return 0;
}

int ml_answer_submit(MlRuntime *rt, const MlConfig *cfg, int32_t input,
                     uint64_t now_ns, int *unlocked) {
    return ml_answer_submit_bank(rt, cfg, input, now_ns, unlocked, NULL);
}

int ml_answer_submit_bank(MlRuntime *rt, const MlConfig *cfg, int32_t input,
                          uint64_t now_ns, int *unlocked, const char *bank_dir) {
    if (unlocked) *unlocked = 0;
    if (rt->state != ML_CHALLENGING) return -1;
    uint32_t day = (uint32_t)(now_ns / (86400ULL * ML_NS_PER_SEC));
    if (day != rt->day_index) {
        rt->day_index = day;
        rt->today_stars = 0;
    }
    MlQuestion q;
    ml_question_for_app(&q, cfg, rt, bank_dir);
    if (ml_answer_check(&q, input)) {
        rt->correct++;
        rt->streak_wrong = 0;
        rt->grade_override = 0; /* back to normal tier on a correct answer */
        if (rt->today_stars < cfg->stars_per_day_cap) {
            rt->today_stars++;
            rt->total_stars++;
        }
        if (!ml_settle_if_done(rt, cfg, now_ns, unlocked))
            next_question(rt, cfg, now_ns);
        return 1;
    }
    ml_after_wrong(rt, cfg, now_ns, unlocked);
    return 0;
}

void ml_sleep_enter(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    if (!cfg->pause_on_sleep || rt->state != ML_PLAYING || rt->paused) return;
    rt->paused_remain_ns = ml_play_remaining_ns(rt, now_ns);
    rt->paused = 1;
}

void ml_sleep_exit(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    if (!rt->paused) return;
    rt->paused = 0;
    if (cfg->enabled && cfg->lock_on_wake) {
        /* Wake path must re-challenge: no direct resume into gameplay. */
        rt->state = ML_LOCKED;
        rt->correct = 0;
        rt->wrong = 0;
        rt->question_deadline_ns = 0;
        rt->play_deadline_ns = 0;
        rt->paused_remain_ns = 0;
        return;
    }
    rt->play_deadline_ns = now_ns + rt->paused_remain_ns;
    rt->paused_remain_ns = 0;
}

void ml_home_pressed(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns) {
    (void)now_ns;
    if (!cfg->enabled) return;
    /* Home must NEVER unlock or extend play time; force back to challenge. */
    if (rt->state != ML_LOCKED) {
        rt->state = ML_LOCKED;
        rt->correct = 0;
        rt->wrong = 0;
        rt->question_deadline_ns = 0;
    }
}
