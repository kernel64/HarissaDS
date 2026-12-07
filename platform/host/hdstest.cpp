// HarissaDS - headless test runner for the PC hosts (MSVC, gcc, ppc64 under
// QEMU). Phase 0: unit tests, version, ROM header inspection.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/cart/hds_header.h"
#include "../../core/common/hds_log.h"
#include "../../core/common/hds_version.h"
#include "../../core/file/hds_zip.h"
#include "../../tests/ref/hds_ref.h"
#include "../../tests/unit/unit_tests.h"

int hds_cputest_main(int argc, char **argv);   // hds_cputest.cpp

int hds_run_main(int argc, char **argv);
int hds_gxtest_main(int argc, char **argv);   // hds_gxtest.cpp
int hds_lockstep_main(int argc, char **argv);  // hds_jittest.cpp
void hds_host_jit_init(void);

static void stdout_sink(int level, const char *line)
{
    FILE *f = level <= HDS_LOG_WARN ? stderr : stdout;
    fprintf(f, "%s\n", line);
    fflush(f);
}

static void usage(void)
{
    printf("hdstest %s - HarissaDS headless runner\n"
           "  --unit              run the unit tests\n"
           "  --version           print the version\n"
           "  --rom-info FILE     decode a ROM's cartridge header (.nds, or inside a .zip)\n"
           "  --ref-...           reference framework (run --ref-help)\n"
           "  --run ROM ...       run a ROM headless (--jit, --jit-stats: recompiler, PowerPC hosts)\n"
           "  --lockstep ROM ...  interpreter vs recompiler, compared after every slice\n"
           "  --cpu-fuzz DIR ...  armfuzz program on one CPU (--jit, --lockstep)\n"
           "  --verbose          debug log lines\n",
           HDS_VERSION_STRING);
}

static u8 *read_file(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 0x40000000L) { fclose(f); return 0; }
    p = (u8 *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    *size = (u32)n;
    return p;
}

static int rom_info(const char *path)
{
    u32 size = 0;
    u8 *data = read_file(path, &size), head[HDS_HEADER_SIZE];
    const u8 *rom = data;
    u32 romSize = size;
    HdsCartHeader h;
    if (!data) { HDS_ERROR("cannot read %s", path); return 1; }
    if (size >= 4 && data[0] == 'P' && data[1] == 'K')
    {
        HdsZipMem m;
        HdsZipReader r;
        HdsZipEntry e;
        m.data = data;
        m.size = size;
        r.user = &m;
        r.size = size;
        r.read = hds_zip_mem_read;
        if (hds_zip_find_rom(&r, &e) || hds_zip_extract(&r, &e, head, HDS_HEADER_SIZE))
        {
            HDS_ERROR("no DS ROM in %s", path);
            free(data);
            return 1;
        }
        printf("zip entry: %s (%u bytes)\n", e.name, e.size);
        rom = head;
        romSize = e.size;
    }
    if (hds_header_parse(&h, rom, romSize < HDS_HEADER_SIZE ? romSize : HDS_HEADER_SIZE))
    {
        HDS_ERROR("%s: too small for a DS header", path);
        free(data);
        return 1;
    }
    printf("title      %s\n", h.title);
    printf("game code  %s  maker %s  unit %u  version %u\n", h.gameCode, h.makerCode, h.unitCode, h.romVersion);
    printf("chip       %u KB, used %u bytes, file %u bytes\n", 128u << (h.capacity & 15), h.usedRomSize, romSize);
    printf("ARM9       rom 0x%08X  entry 0x%08X  ram 0x%08X  size 0x%X\n", h.arm9.romOffset, h.arm9.entry,
           h.arm9.ramAddress, h.arm9.size);
    printf("ARM7       rom 0x%08X  entry 0x%08X  ram 0x%08X  size 0x%X\n", h.arm7.romOffset, h.arm7.entry,
           h.arm7.ramAddress, h.arm7.size);
    printf("logo crc   %04X (%s)  header crc %04X computed %04X (%s)\n", h.logoCrc,
           hds_header_logo_ok(&h) ? "ok" : "not CF56: direct boot only", h.headerCrc, h.headerCrcComputed,
           hds_header_valid(&h) ? "ok" : "BAD");
    free(data);
    return hds_header_valid(&h) ? 0 : 1;
}

int main(int argc, char **argv)
{
    int i;
    hds_log_set_sink(stdout_sink);
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--verbose")) hds_log_set_level(HDS_LOG_DEBUG);
    if (argc < 2) { usage(); return 2; }
    if (!strcmp(argv[1], "--cpu-fuzz")) return hds_cputest_main(argc, argv);
    if (!strncmp(argv[1], "--ref-", 6)) return hds_ref_main(argc, argv);   // reference framework (tests/ref)
    if (!strcmp(argv[1], "--run")) return hds_run_main(argc, argv);         // run a ROM (hds_run.cpp)
    if (!strcmp(argv[1], "--lockstep")) return hds_lockstep_main(argc, argv);   // hds_jittest.cpp
    if (!strcmp(argv[1], "--gx-hwdata")) return hds_gxtest_main(argc, argv); // 3D vs hardware data (hds_gxtest.cpp)
    if (!strcmp(argv[1], "--version"))
    {
        printf("HarissaDS %s\n", HDS_VERSION_STRING);
        return 0;
    }
    if (!strcmp(argv[1], "--unit"))
    {
        int tests = 0, checks = 0, failed;
        hds_host_jit_init();   // code memory for the recompiler tests (PowerPC hosts)
        failed = hds_run_all_unit_tests(&tests, &checks);
        printf("UNIT %s: %d tests, %d checks, %d failed\n", failed ? "FAIL" : "OK", tests, checks, failed);
        return failed ? 1 : 0;
    }
    if (!strcmp(argv[1], "--rom-info") && argc >= 3)
        return rom_info(argv[2]);
    usage();
    return 2;
}
