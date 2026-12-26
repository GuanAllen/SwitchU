/* MathLock pure C99 core - shared by Switch sysmodule and PC host simulator.
 * No libnx / POSIX-only dependencies. All time values are monotonic nanoseconds.
 */
#ifndef ML_CORE_H
#define ML_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define ML_NS_PER_SEC   (1000000000ULL)
#define ML_PROMPT_MAX   512  /* up to ~170 Chinese chars in a long stem */
#define ML_OPT_MAX      128  /* up to ~42 Chinese chars per choice label */
#define ML_PATH_MAX     256

/* Subjects are a bitmask in MlConfig.subject_mask: bit (subject-1).
 * New subjects can be appended without breaking the on-disk INI or ledger. */
typedef enum {
    ML_SUBJECT_MATH    = 1,
    ML_SUBJECT_CHINESE = 2,
    ML_SUBJECT_ENGLISH = 3,
    ML_SUBJECT_SCIENCE = 4, /* 百科 */
    ML_SUBJECT_MAX     = 4
} MlSubject;

typedef enum {
    ML_ANSWER_NUMBER = 0, /* numeric keypad, integer answer */
    ML_ANSWER_CHOICE = 1  /* 4 options, answer 1..4 (A/B/C/D) */
} MlAnswerType;

typedef struct {
    uint8_t  enabled;               /* 0 = master bypass (parent maintenance only) */
    uint8_t  grade;                 /* 0 = random per question, 1..6 = fixed */
    uint8_t  pause_on_sleep;        /* 1 = pause play countdown while sleeping */
    uint8_t  lock_on_wake;          /* 1 = force challenge again on wake */
    uint8_t  questions_per_unlock;      /* 1..10 total questions per challenge, default 10 */
    uint8_t  min_correct_to_play;       /* 1..10 minimum correct to earn play time, default 7 */
    uint8_t  bonus_minutes_per_correct; /* 0..15 extra minutes per correct above minimum, default 3 */
    uint8_t  wrong_penalty_minutes;     /* 0..30, default 0 (mistakes go to review book, no deduction) */
    uint16_t play_minutes;              /* 1..240, base minutes at minimum correct, default 20 */
    uint16_t question_timeout_sec;      /* 0 = no timeout, 1..300 */
    uint8_t  stars_per_day_cap;     /* 1..30, daily star earning cap */
    uint8_t  pet_unlock_all;        /* 1 = all 22 buddies available immediately */
    uint8_t  pet_species;           /* 0..21: buddy shown on Switch, chosen in NAS */
    uint8_t  subject_mask;          /* bit0=math, bit1=chinese, bit2=english, bit3=science */
    uint8_t  reserved0;
    uint32_t seed;                  /* deterministic PRNG seed */
    uint32_t passcode_hash;         /* parent passcode hash (M5), 0 = unset */
} MlConfig;

typedef struct {
    char     prompt[ML_PROMPT_MAX];
    int32_t  answer;                /* NUMBER: integer, CHOICE: 1..4 */
    uint8_t  grade;
    uint8_t  kind;                  /* question type id, for tests/statistics */
    uint8_t  subject;               /* MlSubject */
    uint8_t  answer_type;           /* MlAnswerType */
    uint16_t qid;                   /* 0 = generated, >0 = offline bank record id */
    char     options[4][ML_OPT_MAX];/* UTF-8, used when answer_type == ML_ANSWER_CHOICE */
} MlQuestion;

typedef enum {
    ML_PLAYING = 0,     /* timer running, input focus belongs to game/qlaunch */
    ML_LOCKED = 1,      /* transition state: overlay created, focus not yet taken */
    ML_CHALLENGING = 2, /* question shown, input focus taken by MathLock */
    ML_WELCOME = 3,     /* friendly intro card; still locked, focus still taken */
    ML_PARENT = 4       /* parent settings gate; still locked */
} MlState;

typedef struct {
    MlState  state;
    uint64_t play_deadline_ns; /* absolute monotonic deadline for ML_PLAYING */
    uint64_t question_deadline_ns; /* 0 = no per-question timeout */
    uint32_t correct;          /* correct answers in current challenge */
    uint32_t wrong;            /* wrong answers in current challenge */
    uint32_t seq;              /* monotonically increasing question counter */
    uint8_t  paused;           /* 1 = sleep pause active */
    uint64_t paused_remain_ns; /* remaining play time saved at sleep start */
    uint8_t  grade_override;   /* 0 = normal, 1..6 = gentler tier after 3 wrong */
    uint8_t  streak_wrong;     /* consecutive wrong answers */
    uint8_t  today_stars;      /* stars earned today (resets on day change) */
    uint32_t day_index;        /* now_ns / 86400s */
    uint32_t total_stars;      /* lifetime stars earned */
    MlQuestion review_slots[3];/* review questions pulled at challenge start */
    uint8_t    review_slot_count;
    char       last_prompt[ML_PROMPT_MAX]; /* avoid consecutive duplicates from bank */
} MlRuntime;

/* Config: defaults, INI load, atomic save. Returns 0 on success. */
void ml_config_default(MlConfig *cfg);
int  ml_config_load(MlConfig *cfg, const char *ini_path);
int  ml_config_save(const MlConfig *cfg, const char *ini_path);
uint32_t ml_config_hash_passcode(const char *digits);

/* Question engine: deterministic for (seed, seq). Math is generated offline;
 * other subjects are picked from the read-only SD card bank (questions.txt/.idx). */
void ml_question_generate(MlQuestion *q, const MlConfig *cfg, uint32_t seq);
/* Runtime-aware generator: honours the temporary gentler tier after 3 wrongs. */
void ml_question_for_runtime(MlQuestion *q, const MlConfig *cfg, const MlRuntime *rt);
/* Full multi-subject entry point. bank_dir = directory containing questions.txt/.idx
 * (e.g. "sdmc:/config/mathlock/"). Passing NULL falls back to math-only. */
void ml_question_for_app(MlQuestion *q, const MlConfig *cfg, const MlRuntime *rt,
                         const char *bank_dir);
uint8_t ml_subject_for_seq(const MlConfig *cfg, uint32_t seq);
const char *ml_subject_name(uint8_t subject);
/* Load one question of a given subject from the offline bank. pick is a zero-based
 * index among matching questions. Returns 0 on success, -1 if unavailable. */
int  ml_bank_load(MlQuestion *q, const char *bank_dir, uint8_t subject,
                  uint32_t pick, uint8_t max_grade);
int  ml_answer_check(const MlQuestion *q, int32_t input);

/* State machine: call ml_state_tick periodically; returns 1 if state changed. */
void ml_runtime_reset(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
int  ml_state_tick(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
/* Called by the app after overlay layer + focus capture succeed (ML_LOCKED -> ML_WELCOME). */
void ml_welcome_begin(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
/* Welcome card's "start" button or parent gate's "back" (ML_WELCOME/ML_LOCKED -> ML_CHALLENGING). */
void ml_challenge_begin(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
/* Tiered reward: 0 if correct < min_correct_to_play, otherwise
 * play_minutes + (correct - min_correct_to_play) * bonus_minutes_per_correct - penalty. */
uint16_t ml_play_minutes_for_correct(const MlConfig *cfg, uint32_t correct);
void ml_parent_open(MlRuntime *rt);
void ml_parent_close(MlRuntime *rt);
/* Submit answer during ML_CHALLENGING. Returns 1=correct, 0=wrong, -1=ignored.
 * Sets *unlocked=1 on the tick that releases the lock. */
int  ml_answer_submit(MlRuntime *rt, const MlConfig *cfg, int32_t input,
                      uint64_t now_ns, int *unlocked);
/* Multi-subject variant: uses the read-only offline bank for non-math subjects. */
int  ml_answer_submit_bank(MlRuntime *rt, const MlConfig *cfg, int32_t input,
                           uint64_t now_ns, int *unlocked, const char *bank_dir);
/* Sleep handling: pause/resume countdown according to cfg->pause_on_sleep.
 * On wake, ml_sleep_exit forces a new challenge when cfg->lock_on_wake is set. */
void ml_sleep_enter(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
void ml_sleep_exit(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);
/* Home button never grants a bypass: at most re-locks immediately. */
void ml_home_pressed(MlRuntime *rt, const MlConfig *cfg, uint64_t now_ns);

/* Policy: MathLock needs exclusive input focus whenever not ML_PLAYING. */
bool ml_focus_decide(const MlRuntime *rt);
uint64_t ml_play_remaining_ns(const MlRuntime *rt, uint64_t now_ns);

/* Small deterministic PRNG exposed for tests. */
uint32_t ml_rng_next(uint32_t *state);

#endif /* ML_CORE_H */
