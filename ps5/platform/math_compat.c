/*
 * PS5MKWii: maths functions the console leaves unresolved.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * lroundf: the SDK's stub libraries list it (libSceLibcInternal), so the link accepts the import, but on the console its
 * import slot stays 0 and the first call jumps to address 0 (17 Dec 2026, firmware 13.60: the whole product's breadcrumb
 * trace, run 2026-12-17/06, crashed in WiiCompiled's unity_runtime_4 constructors, whose only imports are __cxa_atexit,
 * used fine by earlier constructors, and lroundf). Bound with --wrap=lroundf. Round half away from zero, as C does;
 * out-of-range and NaN inputs are unspecified in C and need no particular answer.
 */
long __wrap_lroundf(float x)
{
    long whole = (long)x; /* truncates toward zero */
    const float rest = x - (float)whole;
    if (rest >= 0.5f)
        ++whole;
    else if (rest <= -0.5f)
        --whole;
    return whole;
}
