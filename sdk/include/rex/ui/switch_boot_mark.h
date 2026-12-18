/**
 * @file        rex/ui/switch_boot_mark.h
 *
 * @brief       Switch 2 port: startup steps written to <NRO folder>/boot.txt, one line each, the file closed after
 *              every line. kaiHEN shows no crash report and a hang before the log opens leaves nothing: the last
 *              line says how far the program got. Implemented in switch_crash_hooks.c; no-ops elsewhere.
 *
 * @license     BSD 3-Clause License
 */
#pragma once

#if defined(__SWITCH2__)
#ifdef __cplusplus
extern "C" {
#endif
void RexBootMark(const char* step);
#ifdef __cplusplus
}
#endif
#define REX_BOOT_MARK(step) RexBootMark(step)
#else
#define REX_BOOT_MARK(step) ((void)0)
#endif
