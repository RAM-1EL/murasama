#pragma once

#if defined(__SWITCH2__)
#include <atomic>

namespace mgr_br {
// Caller and number of tagged indirect calls in its generated body.
struct Caller { unsigned pc, count; };
inline constexpr Caller callers[] = {
    {0x82286DB0, 1}, {0x82BBFCE8, 2}, {0x82BBFC30, 2}, {0x82BBFDB8, 2},
    {0x822E72D8, 1}, {0x8298EE28, 3}, {0x829DBFF0, 1}, {0x8248EFF0, 7},
    {0x8299A020, 3}, {0x827AED70, 1}, {0x828AD720, 1}, {0x82A19528, 2},
    {0x82C38B38, 1}, {0x827FFB80, 2}, {0x82801470, 1},
    {0x829248C8, 3}, {0x823317B0, 1}, {0x8232EC08, 1}, {0x82C4F1F0, 2},
    {0x82A3F170, 3}, {0x82C36668, 1}, {0x82C4F668, 1}, {0x828661B8, 2},
    {0x824DACA8, 3}, {0x824AA248, 10}, {0x8232E530, 2}, {0x828E4648, 2},
    {0x827AB860, 1}, {0x824C3588, 1}, {0x827A7178, 1}, {0x824CA130, 4},
    {0x82460460, 4}, {0x82877770, 1}, {0x827FE668, 2}, {0x827599C0, 2},
    {0x827FFA68, 1}, {0x82283168, 1}, {0x8245BCC8, 26}, {0x828DC490, 1},
    {0x828DCF28, 3}, {0x82A4E530, 1}, {0x82BBDB08, 1}, {0x828B10B0, 1},
    {0x827FE590, 1}, {0x8298C278, 6}, {0x8299E0F0, 3}, {0x82BDE040, 2},
    {0x829B1EB0, 8}, {0x82429570, 2}, {0x829D8728, 2}, {0x82422080, 1},
    {0x82BBFB20, 1}, {0x828D7270, 1}, {0x82A142F0, 1}, {0x824D8570, 3},
    {0x82876068, 2}, {0x82482428, 5}, {0x8295C868, 1}, {0x8282B1F8, 1},
    {0x824C16B8, 1}, {0x82928398, 3}, {0x82446680, 4}, {0x826BD240, 2},
    {0x8275A0C0, 2}, {0x8244BD68, 1}, {0x82320350, 1}, {0x828BFF30, 1},
    {0x8245CE90, 34}, {0x82BBF7F8, 1}, {0x82BBFBA8, 1}, {0x82BBE740, 1},
    {0x82BCFE80, 1}, {0x82920CE0, 1}, {0x829DDDC0, 3}, {0x826BD2D8, 2},
    {0x826BDFE8, 2}, {0x8259E498, 3}, {0x82878280, 6}, {0x827594B0, 2},
    {0x8245B460, 5}, {0x826BC988, 3}, {0x827B3B60, 1}, {0x829DE768, 3},
    {0x824AC020, 12}, {0x829C72B8, 1}, {0x82281B80, 1}, {0x82759388, 2},
    {0x82A13E90, 1}, {0x824839A0, 1}, {0x824BC748, 1}, {0x828231F0, 1},
    {0x8246DD48, 5}, {0x82470280, 5}, {0x826B9BE0, 12}, {0x82422ED0, 1},
    {0x825A4B88, 20}, {0x824DE930, 6}, {0x82D14838, 2}, {0x8245F618, 4},
    {0x8282CAD8, 3},
};
constexpr unsigned Index(unsigned pc, unsigned site) {
  unsigned n = 0;
  for (auto c : callers) {
    if (c.pc == pc && site < c.count) return n + site;
    n += c.count;
  }
  return n;
}
inline constexpr unsigned size = Index(0, 0);
enum Mode : unsigned { Original, Direct, Sample, Wide };
extern std::atomic<unsigned> mode;
void Record(unsigned index, unsigned target, bool hit);
}  // namespace mgr_br

REX_EXTERN(__imp__sub_822C1490);
REX_EXTERN(__imp__sub_82BBC8C8);
REX_EXTERN(__imp__sub_82BBC8C0);
REX_EXTERN(__imp__sub_82BBC8D0);

// Check both guest address and live dispatch entry. A replacement, hook or
// unregistered target must go through the full resolver. Keep the actual
// generated body as the sole implementation, including after regeneration.
#define MGR_BR_TRY(caller, site, pc, expected, fn)                           \
  if constexpr ((caller) == (pc) && (site) == 0) {                          \
    if (br_target == (expected) && REX_LOOKUP_FUNC(base, expected) == &fn) { \
      if (br_mode == mgr_br::Direct) {                                      \
        REX_PROFILE_INDIRECT_DISPATCH();                                    \
        fn(ctx, base);                                                      \
        break;                                                              \
      }                                                                     \
      br_hit = true;                                                        \
    }                                                                       \
  }

#undef REX_CALL_INDIRECT_FUNC_AT
#define REX_CALL_INDIRECT_FUNC_AT(caller, site, x)                             \
  do {                                                                         \
    constexpr unsigned br_index = mgr_br::Index(caller, site);                 \
    const uint32_t br_target = (x);                                            \
    if constexpr (br_index < mgr_br::size) {                                   \
      const unsigned br_mode = mgr_br::mode.load(std::memory_order_relaxed);   \
      if (br_mode != mgr_br::Original) {                                       \
        bool br_hit = false;                                                   \
        MGR_BR_TRY(caller, site, 0x82286DB0, 0x822C1490, __imp__sub_822C1490) \
        MGR_BR_TRY(caller, site, 0x82BBFCE8, 0x82BBC8C8, __imp__sub_82BBC8C8) \
        MGR_BR_TRY(caller, site, 0x82BBFC30, 0x82BBC8C0, __imp__sub_82BBC8C0) \
        MGR_BR_TRY(caller, site, 0x82BBFDB8, 0x82BBC8D0, __imp__sub_82BBC8D0) \
        if (br_mode == mgr_br::Wide || (br_index < 30 && br_mode == mgr_br::Sample))  \
          mgr_br::Record(br_index, br_target, br_hit); \
      }                                                                        \
    }                                                                          \
    REX_CALL_INDIRECT_FUNC(br_target);                                         \
  } while (0)
#endif
