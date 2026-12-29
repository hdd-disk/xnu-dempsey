/*
 * Host side regression test for hfs_locator.c (the Dempsey root volume
 * locator).
 *
 * The locator runs inside the kernel and cannot be exercised there, so this
 * test compiles the very same source file on the host and drives it with
 *
 *   - a synthetic HFS+ volume, and
 *   - a real card image, with the sector count the card reports overridable.
 *
 * The card of this board is a raw flash of the root volume: the HFS+ volume
 * header sits at byte 1024 of the card and the volume covers the card from
 * its first sector.  There is no file system container.
 *
 * Build (from this directory):
 *   cc -O2 -I../../iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform \
 *      -o hlstest hlstest.c \
 *      ../../iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/hfs_locator.c
 *
 * Run:
 *   ./hlstest [card.img [sectors]]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "hfs_locator.h"

#define SEC 512U

static int failures;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static void le_put32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}
static void le_put64(uint8_t *p, uint64_t v)
{
    le_put32(p, (uint32_t)v); le_put32(p + 4, (uint32_t)(v >> 32));
}
static void be_put32(uint8_t *p, uint32_t v)
{
    p[0] = (v >> 24) & 0xff; p[1] = (v >> 16) & 0xff;
    p[2] = (v >> 8) & 0xff;  p[3] = v & 0xff;
}

/* A minimal, cleanly unmounted HFS+/HFSX volume header. */
static void hfs_header(uint8_t *h, uint32_t blocksize, uint32_t blocks, int hfsx)
{
    memset(h, 0, 512);
    if (hfsx) { h[0] = 0x48; h[1] = 0x58; h[2] = 0x00; h[3] = 0x05; }
    else      { h[0] = 0x48; h[1] = 0x2b; h[2] = 0x00; h[3] = 0x04; }
    h[4] = 0x00; h[5] = 0x00; h[6] = 0x01; h[7] = 0x00; /* attributes: unmounted */
    be_put32(h + 40, blocksize);
    be_put32(h + 44, blocks);
    be_put32(h + 48, blocks / 2);
}

/* A volume of the given size with the primary header at byte 1024 and the
 * alternate header at the end. */
static uint8_t *make_volume(uint32_t blocksize, uint32_t blocks, int hfsx, uint64_t *bytes)
{
    uint64_t total = (uint64_t)blocksize * blocks;
    uint8_t *buf = calloc(1, total);
    if (!buf) { fprintf(stderr, "out of memory\n"); exit(2); }
    hfs_header(buf + 1024, blocksize, blocks, hfsx);
    hfs_header(buf + total - 1024, blocksize, blocks, hfsx);
    *bytes = total;
    return buf;
}

/* ------------------------------------------------------------------ */
/* the driver                                                          */
/* ------------------------------------------------------------------ */
static uint8_t *img;
static uint64_t img_sectors;
static int img_fd = -1;
static unsigned flaky;          /* damage every n-th read (0 = never) */
static unsigned flaky_count;

static int rd(void *cookie, uint64_t lba, uint8_t out[512])
{
    (void)cookie;
    if (img_fd >= 0) {
        ssize_t n = pread(img_fd, out, 512, (off_t)lba * 512);
        return (n == 512) ? 0 : 1;
    }
    if (lba >= img_sectors) return 1;
    memcpy(out, img + lba * SEC, 512);
    /* A marginal card returns a damaged sector now and then. */
    if (flaky && (++flaky_count % flaky) == 0)
        out[0] ^= 0x88;
    return 0;
}

static int run(const char *what, uint64_t expected)
{
    struct hls_io io = { NULL, rd, img_sectors };
    struct hls_limits lim = { 131072U, expected };
    struct hls_work *w = malloc(sizeof(*w));
    struct hls_extent ext[16];
    struct hls_image im;
    int rc = hls_locate(&io, &lim, w, ext, 16, &im);

    printf("  %-26s rc=%3d", what, rc);
    if (rc == HLS_OK) {
        printf("  bytes=%llu sectors=%u hfs=%04x/%u blocks=%u/%u",
               (unsigned long long)im.file_bytes, im.image_sectors,
               im.hfs_signature, im.hfs_version, im.hfs_block_bytes, im.hfs_blocks);
    } else {
        printf("  reads=%u probe=%u/%d head=%02x%02x%02x%02x",
               w->reads, w->probe_lba, w->probe_error,
               w->probe_head[0], w->probe_head[1], w->probe_head[2], w->probe_head[3]);
    }
    printf("\n");
    free(w);
    return rc;
}

/* A partitioned card: a protective MBR, a GPT header at LBA 1 and the volume
 * in partition 1. */
static void run_gpt_card(const char *what, uint32_t blocksize, uint32_t blocks,
                         int hfsx, uint64_t expected)
{
    uint64_t bytes = 0;
    uint8_t *vol = make_volume(blocksize, blocks, hfsx, &bytes);
    uint64_t partstart = 2048;
    uint64_t volsectors = bytes / SEC;
    uint64_t cardsectors = partstart + volsectors + 34;
    uint8_t *disk = calloc(1, cardsectors * SEC);
    if (!disk) { fprintf(stderr, "out of memory\n"); exit(2); }
    memcpy(disk + partstart * SEC, vol, (size_t)bytes);

    disk[450] = 0xee;                          /* protective MBR */
    disk[510] = 0x55; disk[511] = 0xaa;
    uint8_t *g = disk + SEC;
    memcpy(g, "EFI PART", 8);
    g[9] = 0x00; g[10] = 0x01; g[11] = 0x00;  /* revision 1.0 */
    le_put32(g + 12, 92);                      /* header size */
    le_put64(g + 48, partstart);               /* first usable LBA */
    le_put64(g + 72, 2);                       /* partition entry LBA */
    le_put32(g + 80, 1);                       /* number of entries */
    le_put32(g + 84, 128);                     /* entry size */
    uint8_t *e = disk + 2 * SEC;
    memcpy(e, "TYPE", 4);
    memcpy(e + 16, "UNIQ", 4);
    le_put64(e + 32, partstart);               /* first LBA */
    le_put64(e + 40, partstart + volsectors - 1);

    img = disk;
    img_sectors = cardsectors;
    if (run(what, expected) != HLS_OK)
        failures++;
    free(disk);
    free(vol);
    img = 0;
}

static void run_volume(const char *what, uint32_t blocksize, uint32_t blocks,
                       int hfsx, uint64_t expected, int expect_fail)
{
    uint64_t bytes = 0;
    uint8_t *vol = make_volume(blocksize, blocks, hfsx, &bytes);
    img = vol;
    img_sectors = bytes / SEC;
    int rc = run(what, expected);
    if (expect_fail ? (rc == HLS_OK) : (rc != HLS_OK))
        failures++;
    free(vol);
    img = 0;
}

int main(int argc, char **argv)
{
    printf("synthetic volumes:\n");
    /* A card that damages every third read must still be found: the
     * locator reads a sector twice and compares. */
    {
        uint64_t bytes = 0;
        uint8_t *vol = make_volume(4096, 64, 1, &bytes);
        img = vol; img_sectors = bytes / SEC;
        flaky = 3; flaky_count = 0;
        if (run("hfsx, flaky card", 0) != HLS_OK)
            failures++;
        flaky = 0;
        free(vol);
        img = 0;
    }
    run_volume("hfs+ volume", 4096, 64, 0, 0, 0);
    run_volume("hfsx volume", 4096, 64, 1, 0, 0);
    run_volume("hfs+ 512 byte blocks", 512, 1024, 0, 0, 0);
    run_volume("hfs+ wrong size expected", 4096, 64, 0, 12345, 1);
    run_gpt_card("hfsx in gpt partition", 4096, 64, 1, 0);

    if (argc > 1) {
        struct stat st;
        img_fd = open(argv[1], O_RDONLY);
        if (img_fd < 0) {
            perror(argv[1]);
            return 2;
        }
        fstat(img_fd, &st);
        img_sectors = (uint64_t)st.st_size / SEC;
        printf("card image %s: %llu sectors\n", argv[1],
               (unsigned long long)img_sectors);
        if (run("card image", 0) != HLS_OK)
            failures++;
        if (argc > 2) {
            uint64_t sectors = strtoull(argv[2], 0, 0);
            printf("card image, card reports %llu sectors:\n",
                   (unsigned long long)sectors);
            img_sectors = sectors;
            if (run("card image", 0) != HLS_OK)
                failures++;
        }
        close(img_fd);
    }

    printf("%s\n", failures ? "FAILURES" : "all good");
    return failures != 0;
}
