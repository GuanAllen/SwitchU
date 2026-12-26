/* Generated offline from PokeAPI/sprites Gen5 animated GIFs (8 frames each).
 * Runtime: palette lookup only, zero PNG/GIF decoding, zero dynamic allocation.
 * Pixel format: 4-bit palette index (0 = transparent), 2 pixels per byte.
 * One shared 15-color palette per species across all frames (no color flicker).
 * Palette entries: RGBA4444 (0xA BBBB GGGG RRRR).
 * Copyright of the artwork belongs to The Pokemon Company; personal use only.
 */
#ifndef ML_PET_SPRITE_FILE_H
#define ML_PET_SPRITE_FILE_H

#include <stdint.h>

#define ML_PET_SPRITE_W      96
#define ML_PET_SPRITE_H      96
#define ML_PET_SPRITE_COUNT  22
#define ML_PET_SPRITE_PX     (ML_PET_SPRITE_W * ML_PET_SPRITE_H / 2)
#define ML_PET_ANIM_FRAMES   8

extern const uint16_t ml_pet_palettes[ML_PET_SPRITE_COUNT][16];
extern const uint8_t  ml_pet_pixels[ML_PET_SPRITE_COUNT][ML_PET_ANIM_FRAMES][ML_PET_SPRITE_PX];

/* Expand one 4bpp animation frame into RGBA4444 u16[96*96] (no malloc). */
void ml_pet_sprite_decode_frame(uint8_t index, uint8_t frame, uint16_t *out);
/* Backward-compatible alias for frame 0. */
void ml_pet_sprite_decode(uint8_t index, uint16_t *out);

#endif /* ML_PET_SPRITE_H */
