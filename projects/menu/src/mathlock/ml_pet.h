/* MathLock pet collection & feeding core (pure C99, shared PC/Switch).
 * All artwork is compiled-in 4bpp palette data (see ml_pet_sprite.h);
 * runtime does a table lookup only — no PNG decoding, no malloc.
 */
#ifndef ML_PET_H
#define ML_PET_H

#include <stdint.h>
#include "ml_pet_sprite.h"

#define ML_PET_INITIAL_UNLOCKED  3u
#define ML_PET_FEEDS_PER_UNLOCK  5u

typedef struct {
    uint16_t    dex_id;
    const char *name;   /* ASCII uppercase, fits the 5x7 bitmap font */
} MlPetSpecies;

typedef struct {
    uint32_t stars_bank;     /* spendable stars in the piggy bank */
    uint16_t total_feeds;    /* drives collection unlocks */
    uint8_t  unlocked_count; /* 3..ML_PET_SPRITE_COUNT */
    uint8_t  selected;       /* 0..unlocked_count-1 */
    uint8_t  hunger;         /* 20..100, never starves */
    uint8_t  happiness;      /* 20..100, never drops below 20 */
    uint32_t exp;            /* growth points: +1 per correct answer, +2 per feed */
    uint32_t last_feed_ts;
} MlPet;

#define ML_PET_EXP_PER_LEVEL 20u

const MlPetSpecies *ml_pet_species(uint8_t index);
void ml_pet_init(MlPet *p);

/* Add earned stars (caller enforces daily cap). */
void ml_pet_add_stars(MlPet *p, uint32_t delta);
/* Add growth points (kept alongside the star bank). */
void ml_pet_add_exp(MlPet *p, uint32_t delta);
/* Companion level derived from exp (1..99) and 0..100 progress to next. */
uint16_t ml_pet_level(const MlPet *p);
uint8_t  ml_pet_level_progress(const MlPet *p);
/* Feed 1 star: returns >=0 newly collected species index, 0 = fed (no new),
 * -1 = not enough stars (unlock still succeeds, no error screen for the kid). */
int  ml_pet_feed(MlPet *p, uint32_t now_sec);
/* Cycle within unlocked species. Returns new selected index or -1 on error. */
int  ml_pet_select(MlPet *p, int delta);
/* Slow decay with hard floor 20 (never starves, never affects unlocking). */
uint8_t ml_pet_hunger_now(const MlPet *p, uint32_t now_sec);
uint8_t ml_pet_mood_now(const MlPet *p, uint32_t now_sec);

/* Parent convenience switch: unlock all 22 species immediately, or revert to
 * the progress implied by total_feeds. */
void ml_pet_set_unlock_all(MlPet *p, int enabled);

int ml_pet_load(MlPet *p, const char *ini_path);
int ml_pet_save(const MlPet *p, const char *ini_path);

#endif /* ML_PET_H */
