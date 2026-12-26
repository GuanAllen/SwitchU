/* Mistake review book - plain C99, shared by Switch sysmodule and PC host.
 * Wrong answers are saved here so the child can retry them later with no
 * immediate point or time deduction. Stored as a small human-readable INI.
 */
#ifndef ML_REVIEW_H
#define ML_REVIEW_H

#include "ml_core.h"

#define ML_REVIEW_MAX      32
#define ML_REVIEW_PER_ROUND 3
/* Placeholder for legacy 3-field entries (prompt|answer|count) whose answer
 * type/options were never stored. Resolved against the question bank at load
 * time; never served to the UI in this state. */
#define ML_REVIEW_UNKNOWN  0xFF

typedef struct {
    char    prompt[ML_PROMPT_MAX];
    int32_t answer;
    uint8_t wrong_count;
    uint8_t answer_type; /* MlAnswerType (0 = numeric pad, 1 = 4 choices) */
    uint8_t subject;     /* MlSubject, 0 = unknown */
    char    options[4][ML_OPT_MAX]; /* only meaningful for choice questions */
} MlReviewItem;

typedef struct {
    MlReviewItem items[ML_REVIEW_MAX];
    uint8_t      count;
    uint8_t      cursor; /* round-robin position for next challenge */
} MlReviewBook;

void    ml_review_init(MlReviewBook *b);
int     ml_review_load(MlReviewBook *b, const char *path);
int     ml_review_save(const MlReviewBook *b, const char *path);
/* Fill in type/options/answer for legacy entries by matching their prompt
 * against <bank_dir>questions.txt. Returns the number of entries recovered. */
int     ml_review_resolve_bank(MlReviewBook *b, const char *bank_dir);
/* Record a missed question. Returns 1 if newly added, 0 if count bumped, -1 if full. */
int     ml_review_add(MlReviewBook *b, const MlQuestion *q);
/* Remove a mastered question. Returns 1 if removed, 0 if not found. */
int     ml_review_master(MlReviewBook *b, const MlQuestion *q);
/* Take up to max_items review questions for the next challenge (round-robin). */
uint8_t ml_review_take(MlReviewBook *b, uint8_t max_items, MlQuestion *out, uint8_t grade);

#endif /* ML_REVIEW_H */
