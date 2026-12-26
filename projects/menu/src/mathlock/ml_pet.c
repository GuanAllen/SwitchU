#include "ml_pet.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const MlPetSpecies g_species[ML_PET_SPRITE_COUNT] = {
    {172, "PICHU"}, {133, "EEVEE"}, {1, "BULBASAUR"}, {25, "PIKACHU"},
    {4, "CHARMANDER"}, {7, "SQUIRTLE"}, {39, "JIGGLYPUFF"}, {52, "MEOWTH"},
    {54, "PSYDUCK"}, {143, "SNORLAX"}, {151, "MEW"}, {2, "IVYSAUR"},
    {5, "CHARMELEON"}, {8, "WARTORTLE"}, {26, "RAICHU"}, {134, "VAPOREON"},
    {135, "JOLTEON"}, {136, "FLAREON"}, {3, "VENUSAUR"}, {6, "CHARIZARD"},
    {9, "BLASTOISE"}, {150, "MEWTWO"},
};

const MlPetSpecies *ml_pet_species(uint8_t index) {
    return index < ML_PET_SPRITE_COUNT ? &g_species[index] : NULL;
}

void ml_pet_init(MlPet *p) {
    memset(p, 0, sizeof(*p));
    p->unlocked_count = ML_PET_INITIAL_UNLOCKED;
    p->selected = 0;
    p->hunger = 90;
    p->happiness = 90;
}

void ml_pet_add_stars(MlPet *p, uint32_t delta) {
    if (p->stars_bank > 0xFFFFFFFFu - delta) p->stars_bank = 0xFFFFFFFFu;
    else p->stars_bank += delta;
}

void ml_pet_add_exp(MlPet *p, uint32_t delta) {
    if (p->exp > 0xFFFFFFFFu - delta) p->exp = 0xFFFFFFFFu;
    else p->exp += delta;
}

uint16_t ml_pet_level(const MlPet *p) {
    uint32_t lv = 1u + p->exp / ML_PET_EXP_PER_LEVEL;
    return (uint16_t)(lv > 99u ? 99u : lv);
}

uint8_t ml_pet_level_progress(const MlPet *p) {
    uint32_t lv = 1u + p->exp / ML_PET_EXP_PER_LEVEL;
    if (lv >= 99u) return 100u;
    return (uint8_t)((p->exp % ML_PET_EXP_PER_LEVEL) * 100u / ML_PET_EXP_PER_LEVEL);
}

static uint8_t unlocked_from_feeds(uint16_t feeds) {
    uint32_t n = ML_PET_INITIAL_UNLOCKED + (uint32_t)feeds / ML_PET_FEEDS_PER_UNLOCK;
    return (uint8_t)(n > ML_PET_SPRITE_COUNT ? ML_PET_SPRITE_COUNT : n);
}

int ml_pet_feed(MlPet *p, uint32_t now_sec) {
    if (p->stars_bank == 0) return -1;
    p->stars_bank--;
    uint8_t before = p->unlocked_count;
    if (p->total_feeds < 0xFFFF) p->total_feeds++;
    p->unlocked_count = unlocked_from_feeds(p->total_feeds);
    p->hunger = (uint8_t)(p->hunger > 75 ? 100 : p->hunger + 25);
    p->happiness = (uint8_t)(p->happiness > 80 ? 100 : p->happiness + 20);
    p->last_feed_ts = now_sec;
    if (p->exp <= 0xFFFFFFFFu - 2u) p->exp += 2u;
    if (p->selected >= p->unlocked_count) p->selected = (uint8_t)(p->unlocked_count - 1);
    if (p->unlocked_count > before)
        return (int)(p->unlocked_count - 1); /* index of the newly collected species */
    return 0;
}

int ml_pet_select(MlPet *p, int delta) {
    if (p->unlocked_count == 0) return -1;
    int n = (int)p->unlocked_count;
    int cur = (int)p->selected;
    int next = (cur + delta) % n;
    if (next < 0) next += n;
    p->selected = (uint8_t)next;
    return next;
}

void ml_pet_set_unlock_all(MlPet *p, int enabled) {
    p->unlocked_count = enabled ? ML_PET_SPRITE_COUNT : unlocked_from_feeds(p->total_feeds);
    if (p->selected >= p->unlocked_count) p->selected = (uint8_t)(p->unlocked_count - 1);
}

uint8_t ml_pet_hunger_now(const MlPet *p, uint32_t now_sec) {
    uint32_t elapsed = now_sec > p->last_feed_ts ? now_sec - p->last_feed_ts : 0;
    uint32_t decay = elapsed / 3600u; /* 1 point per hour */
    uint32_t v = p->hunger > decay ? (uint32_t)p->hunger - decay : 20u;
    return (uint8_t)(v < 20u ? 20u : (v > 100u ? 100u : v));
}

uint8_t ml_pet_mood_now(const MlPet *p, uint32_t now_sec) {
    uint8_t h = ml_pet_hunger_now(p, now_sec);
    uint32_t m = p->happiness;
    if (m > h) m = h;
    return (uint8_t)(m < 20u ? 20u : m);
}

static void trim(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    size_t n = strlen(p);
    while (n > 0 && (p[n-1] == ' ' || p[n-1] == '\t' || p[n-1] == '\r' || p[n-1] == '\n')) p[--n] = '\0';
    if (p != s) memmove(s, p, n + 1);
}

int ml_pet_load(MlPet *p, const char *ini_path) {
    ml_pet_init(p);
    FILE *f = fopen(ini_path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0] == '[' || line[0] == ';' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line, *v = eq + 1;
        trim(k); trim(v);
        char *c = strchr(v, ';');
        if (c) { *c = '\0'; trim(v); }
        unsigned long n = strtoul(v, NULL, 10);
        if (strcmp(k, "stars") == 0) p->stars_bank = (uint32_t)n;
        else if (strcmp(k, "total_feeds") == 0) p->total_feeds = (uint16_t)(n > 65535 ? 65535 : n);
        else if (strcmp(k, "unlocked_count") == 0) {
            p->unlocked_count = (uint8_t)(n < ML_PET_INITIAL_UNLOCKED ? ML_PET_INITIAL_UNLOCKED :
                                 (n > ML_PET_SPRITE_COUNT ? ML_PET_SPRITE_COUNT : n));
            if (p->unlocked_count < unlocked_from_feeds(p->total_feeds))
                p->unlocked_count = unlocked_from_feeds(p->total_feeds);
        } else if (strcmp(k, "selected") == 0) {
            p->selected = (uint8_t)(n < ML_PET_SPRITE_COUNT ? n : ML_PET_SPRITE_COUNT - 1);
        } else if (strcmp(k, "hunger") == 0) p->hunger = (uint8_t)(n < 20 ? 20 : (n > 100 ? 100 : n));
        else if (strcmp(k, "happiness") == 0) p->happiness = (uint8_t)(n < 20 ? 20 : (n > 100 ? 100 : n));
        else if (strcmp(k, "last_feed_ts") == 0) p->last_feed_ts = (uint32_t)n;
        else if (strcmp(k, "exp") == 0) p->exp = (uint32_t)n;
    }
    fclose(f);
    if (p->selected >= p->unlocked_count) p->selected = 0;
    return 0;
}

int ml_pet_save(const MlPet *p, const char *ini_path) {
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", ini_path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "[pocket]\nstars=%u\nlast_feed_ts=%u\n\n"
               "[collection]\ntotal_feeds=%u\nunlocked_count=%u\nselected=%u\n\n"
               "[stats]\nhunger=%u\nhappiness=%u\nexp=%u\n",
            (unsigned)p->stars_bank, (unsigned)p->last_feed_ts,
            (unsigned)p->total_feeds, (unsigned)p->unlocked_count,
            (unsigned)p->selected, (unsigned)p->hunger, (unsigned)p->happiness,
            (unsigned)p->exp);
    if (fclose(f) != 0) { remove(tmp); return -1; }
    // sdmc (Nintendo FS) refuses rename() onto an existing entry, so drop the
    // old file first. If the rename still fails, fall back to a direct write
    // so a save is never silently lost (stars bank / pet selection).
    remove(ini_path);
    if (rename(tmp, ini_path) == 0) return 0;
    remove(tmp);
    f = fopen(ini_path, "w");
    if (!f) return -1;
    fprintf(f, "[pocket]\nstars=%u\nlast_feed_ts=%u\n\n"
               "[collection]\ntotal_feeds=%u\nunlocked_count=%u\nselected=%u\n\n"
               "[stats]\nhunger=%u\nhappiness=%u\nexp=%u\n",
            (unsigned)p->stars_bank, (unsigned)p->last_feed_ts,
            (unsigned)p->total_feeds, (unsigned)p->unlocked_count,
            (unsigned)p->selected, (unsigned)p->hunger, (unsigned)p->happiness,
            (unsigned)p->exp);
    if (fclose(f) != 0) return -1;
    return 0;
}
