#pragma once
/* Shared sound-format identities. Title UI catalogues choose which donors
 * they expose, independently of this decoder's maximum supported set. */
enum {
    S3_DONOR_S1, S3_DONOR_S2, S3_DONOR_AUG, S3_DONOR_WAI,
    S3_DONOR_PROTO, S3_DONOR_S3, S3_DONOR_SK,
    S3_DONOR_SEP14, S3_DONOR_MAY17,
    S3_ROM_DONOR_COUNT = 9,
    S3_THEME_COUNT = 5
};
