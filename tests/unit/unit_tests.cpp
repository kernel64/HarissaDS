// The list of unit tests, shared by every target (hdstest on the host and
// under QEMU, and the Xbox 360 build, which runs them at start-up).
// No static registration: the XDK linker drops unreferenced objects, so each
// test is declared and listed here by hand.
#include "unit_tests.h"

void test_types(HdsTestContext *ctx);
void test_cheat_ards(HdsTestContext *ctx);
void test_input_script(HdsTestContext *ctx);
void test_padmap(HdsTestContext *ctx);
void test_rewind(HdsTestContext *ctx);
void test_wav(HdsTestContext *ctx);
void test_host_byte_order(HdsTestContext *ctx);
void test_bswap(HdsTestContext *ctx);
void test_endian_loads(HdsTestContext *ctx);
void test_endian_stores(HdsTestContext *ctx);
void test_crc(HdsTestContext *ctx);
void test_ppc_emit(HdsTestContext *ctx);
void test_jit(HdsTestContext *ctx);
void test_jit_math(HdsTestContext *ctx);
void test_arm_pu_map(HdsTestContext *ctx);
void test_ds_cache_timing(HdsTestContext *ctx);
void test_zip(HdsTestContext *ctx);
void test_png(HdsTestContext *ctx);
void test_header(HdsTestContext *ctx);
void test_hash(HdsTestContext *ctx);
void test_prof(HdsTestContext *ctx);
void test_mem_poison(HdsTestContext *ctx);
void test_ref_compare(HdsTestContext *ctx);
void test_ref_salsa(HdsTestContext *ctx);
void test_ds_math(HdsTestContext *ctx);
void test_hle_bios_swi(HdsTestContext *ctx);
void test_hle_bios_dispatch(HdsTestContext *ctx);
void test_ds_vram(HdsTestContext *ctx);
void test_ds_rom_stream(HdsTestContext *ctx);
void test_ds_ipc(HdsTestContext *ctx);
void test_ds_lid_mic(HdsTestContext *ctx);
void test_ds_rumble(HdsTestContext *ctx);
void test_firmware_user(HdsTestContext *ctx);
void test_ds_rtc(HdsTestContext *ctx);
void test_spu_fast(HdsTestContext *ctx);
void test_gpu2d(HdsTestContext *ctx);
void test_g2d(HdsTestContext *ctx);
void test_arm_alu_flags(HdsTestContext *ctx);
void test_arm_shifter_carry(HdsTestContext *ctx);
void test_arm_load_align(HdsTestContext *ctx);
void test_arm_block_transfer(HdsTestContext *ctx);
void test_arm_thumb_bl(HdsTestContext *ctx);
void test_arm_blx(HdsTestContext *ctx);
void test_arm_swi(HdsTestContext *ctx);
void test_arm_irq(HdsTestContext *ctx);
void test_arm_banking(HdsTestContext *ctx);
void test_arm_dsp(HdsTestContext *ctx);
void test_arm_arm7_coproc(HdsTestContext *ctx);
void test_arm_cp15(HdsTestContext *ctx);
void test_arm_thumb_misc(HdsTestContext *ctx);
void test_gx_matrix(HdsTestContext *ctx);
void test_gx_stacks(HdsTestContext *ctx);
void test_gx_shadow(HdsTestContext *ctx);
void test_gx_clipping(HdsTestContext *ctx);
void test_gx_texture(HdsTestContext *ctx);
void test_gx_edges(HdsTestContext *ctx);
void test_gx_lines(HdsTestContext *ctx);
void test_gx_span_exact(HdsTestContext *ctx);
void test_gx_fog_exact(HdsTestContext *ctx);
void test_gx_aa_mix(HdsTestContext *ctx);
void test_thread(HdsTestContext *ctx);
void test_state_rle(HdsTestContext *ctx);
void test_state_round_trip(HdsTestContext *ctx);
void test_state_refused(HdsTestContext *ctx);
void test_wifi(HdsTestContext *ctx);
void test_wifi_waitcnt(HdsTestContext *ctx);
void test_save_profile(HdsTestContext *ctx);
void test_save_detect(HdsTestContext *ctx);
void test_save_chips(HdsTestContext *ctx);
void test_save_state_detect(HdsTestContext *ctx);

static const HdsTestCase s_tests[] = {
    { "types", test_types },
    { "cheat ards", test_cheat_ards },
    { "input script", test_input_script },
    { "padmap", test_padmap },
    { "rewind", test_rewind },
    { "wav", test_wav },
    { "host_byte_order", test_host_byte_order },
    { "bswap", test_bswap },
    { "endian_loads", test_endian_loads },
    { "endian_stores", test_endian_stores },
    { "crc", test_crc },
    { "ppc_emit", test_ppc_emit },
    { "jit", test_jit },
    { "jit math", test_jit_math },
    { "arm pu map", test_arm_pu_map },
    { "ds cache timing", test_ds_cache_timing },
    { "zip", test_zip },
    { "png", test_png },
    { "cart header", test_header },
    { "hash", test_hash },
    { "prof", test_prof },
    { "mem poison", test_mem_poison },
    { "ref compare", test_ref_compare },
    { "ref salsa", test_ref_salsa },
    { "ds math", test_ds_math },
    { "hle bios swi", test_hle_bios_swi },
    { "hle bios dispatch", test_hle_bios_dispatch },
    { "ds vram", test_ds_vram },
    { "ds rom stream", test_ds_rom_stream },
    { "ds ipc", test_ds_ipc },
    { "ds lid mic", test_ds_lid_mic },
    { "ds rumble", test_ds_rumble },
    { "firmware user", test_firmware_user },
    { "ds rtc", test_ds_rtc },
    { "spu fast", test_spu_fast },
    { "gpu2d", test_gpu2d },
    { "gpu2d gpu data", test_g2d },
    { "arm alu flags", test_arm_alu_flags },
    { "arm shifter carry", test_arm_shifter_carry },
    { "arm load align", test_arm_load_align },
    { "arm block transfer", test_arm_block_transfer },
    { "arm thumb bl", test_arm_thumb_bl },
    { "arm blx", test_arm_blx },
    { "arm swi", test_arm_swi },
    { "arm irq", test_arm_irq },
    { "arm banking", test_arm_banking },
    { "arm dsp", test_arm_dsp },
    { "arm arm7 coproc", test_arm_arm7_coproc },
    { "arm cp15", test_arm_cp15 },
    { "arm thumb misc", test_arm_thumb_misc },
    { "gx matrix", test_gx_matrix },
    { "gx stacks", test_gx_stacks },
    { "gx shadow", test_gx_shadow },
    { "gx clipping", test_gx_clipping },
    { "gx texture", test_gx_texture },
    { "gx edges", test_gx_edges },
    { "gx lines", test_gx_lines },
    { "gx span exact", test_gx_span_exact },
    { "gx fog exact", test_gx_fog_exact },
    { "gx aa mix", test_gx_aa_mix },
    { "thread", test_thread },
    { "state rle", test_state_rle },
    { "state round trip", test_state_round_trip },
    { "state refused", test_state_refused },
    { "wifi", test_wifi },
    { "wifi waitcnt", test_wifi_waitcnt },
    { "save profile", test_save_profile },
    { "save detect", test_save_detect },
    { "save chips", test_save_chips },
    { "save state detect", test_save_state_detect },
};

int hds_run_all_unit_tests(int *testsOut, int *checksOut)
{
    if (testsOut)
        *testsOut = (int)HDS_ARRAY_COUNT(s_tests);
    return hds_run_unit_tests(s_tests, (int)HDS_ARRAY_COUNT(s_tests), checksOut);
}
