// Enumerate the keys of Sail's instruction form tables. Nothing executes.
#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cstdio>
#include <initializer_list>

using namespace x86;

int main() {
  Model m;
  m.model_init();
  m.zinitializze_registers(UNIT);
  enable_all_features(m);
  m.zhas_sse4a = true;

  for (int op = 0xd8; op <= 0xdf; op++)
    for (int modrm = 0; modrm < 256; modrm++)
      if (!m.zx87_undefined(op, modrm))
        printf("x87 %02x %02x\n", op, modrm);

  // pp in the VEX and EVEX encodings. F3 precedes F2 here.
  constexpr zMandatoryPrefix prefixes[] = {zMP_NONE, zMP_66, zMP_F3, zMP_F2};
  for (int map : {1, 2, 3, 5, 6}) {
    auto evex = map == 1 ? &Model::zevex_form_0f
              : map == 2 ? &Model::zevex_form_0f38
              : map == 3 ? &Model::zevex_form_0f3a
              : map == 5 ? &Model::zevex_form_map5
                         : &Model::zevex_form_map6;
    for (int op = 0; op < 256; op++) {
      for (int pp = 0; pp < 4; pp++) {
        auto mp = prefixes[pp];
        if (map <= 3) {
          bool legacy = false;
          for (int d = 0; d < 8; d++) {
            auto forms = map == 1 ? m.zsimd_0f_forms(op, mp, d)
                       : map == 2 ? m.zsimd_0f38_forms(op, mp)
                                  : m.zsimd_0f3a_forms(op, mp);
            legacy |= forms != zRMF_None;
          }
          if (legacy)
            printf("legacy %d %d %02x\n", map, pp, op);

          bool vex = false;
          for (auto mode : {zLongMode, zCompatibilityMode})
            for (auto vendor : {zVendor_Intel, zVendor_AMD}) {
              m.zcur_mode = mode;
              m.zvendor = vendor;
              vex |= (map == 1 ? m.zvex_forms_0f(op, mp)
                    : map == 2 ? m.zvex_forms_0f38(op, mp)
                               : m.zvex_forms_0f3a(op, mp)) != 0;
            }
          if (vex)
            printf("vex %d %d %02x\n", map, pp, op);
        }

        bool found = false;
        for (int d = 0; d < 8; d++)
          for (int w : {0, 1})
            for (bool reg : {false, true}) {
              zoptionzIREvexFormzK result{};
              (m.*evex)(&result, op, pp, w, d, reg);
              found |= result.kind == Kind_zSomezIREvexFormzK;
            }
        if (found)
          printf("evex %d %d %02x\n", map, pp, op);
      }
    }
  }
  m.model_fini();
}
