/* Compiled provenance shared by ordinary and companion runners. */
#include "build_quality.h"
#include "genesis_build_info.h"
#include <stdio.h>

/* This string describes the compiled translation unit, not its CMake cache.
 * It is retained through the normal build-info/log path, including with IPO.
 * Packaging must reject an old quick executable after release-only configure.
 */
#ifndef GENESIS_BUILD_PROFILE
#define GENESIS_BUILD_PROFILE "unknown"
#endif
#ifndef GENESIS_EXECUTION_PROFILE
#define GENESIS_EXECUTION_PROFILE "unknown"
#endif
#ifdef GEN_ENABLE_TRACE
#define GENESIS_QUALITY_TRACE "1"
#else
#define GENESIS_QUALITY_TRACE "0"
#endif
#ifdef GEN_DEV_TRACE
#define GENESIS_QUALITY_DEV_TRACE "1"
#else
#define GENESIS_QUALITY_DEV_TRACE "0"
#endif
#ifdef SONIC_REVERSE_DEBUG
#define GENESIS_QUALITY_REVERSE "1"
#else
#define GENESIS_QUALITY_REVERSE "0"
#endif
#ifdef GENESIS_COSIM
#define GENESIS_QUALITY_COSIM "1"
#else
#define GENESIS_QUALITY_COSIM "0"
#endif
#if defined(GENESIS_QA_STOP) && GENESIS_QA_STOP
#define GENESIS_QUALITY_QA_STOP "1"
#else
#define GENESIS_QUALITY_QA_STOP "0"
#endif
#if defined(GENESIS_LLE_BUILD) && GENESIS_LLE_BUILD
#define GENESIS_QUALITY_LLE "1"
#else
#define GENESIS_QUALITY_LLE "0"
#endif
#if (defined(__GNUC__) || defined(__clang__)) && defined(__OPTIMIZE__) && __OPTIMIZE__
#define GENESIS_QUALITY_OPTIMIZED "1"
#else
#define GENESIS_QUALITY_OPTIMIZED "0"
#endif
#ifdef NDEBUG
#define GENESIS_QUALITY_NDEBUG "1"
#else
#define GENESIS_QUALITY_NDEBUG "0"
#endif
#if defined(GENESIS_REVIEW_INTERFACE) && GENESIS_REVIEW_INTERFACE
#define GENESIS_QUALITY_REVIEW "|review=1"
#else
#define GENESIS_QUALITY_REVIEW ""
#endif

static const char s_build_quality[] =
    "GENESIS_BUILD_QUALITY_V1|profile=" GENESIS_BUILD_PROFILE
    "|execution=" GENESIS_EXECUTION_PROFILE
    "|trace=" GENESIS_QUALITY_TRACE
    "|dev_trace=" GENESIS_QUALITY_DEV_TRACE
    "|reverse=" GENESIS_QUALITY_REVERSE
    "|cosim=" GENESIS_QUALITY_COSIM
    "|qa_stop=" GENESIS_QUALITY_QA_STOP
    "|lle=" GENESIS_QUALITY_LLE
    "|optimized=" GENESIS_QUALITY_OPTIMIZED
    "|ndebug=" GENESIS_QUALITY_NDEBUG GENESIS_QUALITY_REVIEW "|END";

#ifndef GENESIS_BUILD_UI_GIT
#define GENESIS_BUILD_UI_GIT "unknown"
#endif
#ifndef GENESIS_BUILD_COMPANION_GIT
#define GENESIS_BUILD_COMPANION_GIT "none"
#endif
/* Volatile pointer reads retain separately terminated stamps even with LTO. */
static const char *volatile commits[] = {
    GENESIS_BUILD_GAME_GIT, GENESIS_BUILD_ENGINE_GIT,
    GENESIS_BUILD_UI_GIT, GENESIS_BUILD_COMPANION_GIT
};
const char *genesis_build_quality(void)
{
    for (unsigned i = 0; i < sizeof commits / sizeof commits[0]; ++i) (void)commits[i];
    return s_build_quality;
}
void genesis_build_quality_report(void)
{
    fprintf(stdout, "%s\nBuild commits: title=%s genesis=%s ui=%s companion=%s\n",
            genesis_build_quality(), commits[0], commits[1], commits[2], commits[3]);
}
