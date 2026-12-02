#pragma once
#include <stdint.h>

enum { GENESIS_SMPS_MAX_DONORS = 9 };

/* Destination-program policy and cartridge-specific repair selection are
 * supplied by title data. Decoder mechanism is shared across consumers. */
typedef struct S3SoundProfile {
    uint32_t bank_base;
    unsigned donor_count;
    unsigned psg_bases[GENESIS_SMPS_MAX_DONORS];
    unsigned pal_track;
    unsigned prototype_super_slot;
    unsigned preserve_ending_slot;
    unsigned legacy_psg_period_policy;
    unsigned prototype_competition_at_jump;
    unsigned prototype_cnz_repair;
    unsigned prototype_modulation_increment;
    unsigned retail_envelope_loop_repair;
    unsigned reserve_logo_sample;
} S3SoundProfile;
