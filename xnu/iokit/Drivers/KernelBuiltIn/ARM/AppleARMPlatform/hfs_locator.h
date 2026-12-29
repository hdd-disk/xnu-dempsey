#ifndef IOS7_LEO_HFS_LOCATOR_H
#define IOS7_LEO_HFS_LOCATOR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define HLS_SECTOR_BYTES 512U
#define HLS_IMAGE_MAGIC 0x48565331U      /* "HVS1" */
#define HLS_CENSUS_MAX 8U
enum hls_error { HLS_OK=0, HLS_ARGUMENT=-1, HLS_IO=-2,
 HLS_FORMAT=-3, HLS_RANGE=-4, HLS_LIMIT=-9,
 HLS_HEADER_OVERWRITTEN=-11 };
typedef int (*hls_read512)(void *cookie,uint64_t physical_lba,uint8_t out[512]);
struct hls_io { void *cookie; hls_read512 read512; uint64_t sectors; };
struct hls_limits { uint32_t read_budget; uint64_t expected_volume_bytes; };
/* Caller heap-owned, never a large kernel stack allocation. No malloc in parser. */
struct hls_work {
 uint8_t sector[512],primary[512],alternate[512],scratch[512];
 uint32_t reads; int backend_error;
 /* Diagnostic: the sector that was rejected last, so the caller can report
  * why the card was not accepted instead of a bare error number. */
 uint32_t probe_lba,probe_count; int probe_error; uint8_t probe_head[32];
 /* Diagnostic: a census of the first sectors of the card: the LBA and the
  * first bytes of each, so the layout of an unknown card can be read off the
  * panic message. */
 uint32_t census_count; uint32_t census_lba[HLS_CENSUS_MAX];
 uint8_t census_head[HLS_CENSUS_MAX][8];
 /* Diagnostic: the LBA of an intact alternate volume header at the end of
  * the card.  It means the card holds the volume but its primary volume
  * header was overwritten - by a partition table laid over the volume. */
 uint32_t alternate_lba;
};
/* The volume is mapped onto the card one to one: one extent covers it. */
struct hls_extent { uint64_t physical_lba; uint32_t logical_lba,sectors; };
struct hls_image {
 uint32_t magic,extent_count,image_sectors,hfs_block_bytes,hfs_blocks;
 uint64_t file_bytes,card_sectors,partition_lba,partition_sectors,data_lba;
 uint16_t hfs_signature,hfs_version;
 /* The primary volume header was overwritten on the card (a partition table
 * laid over the volume).  The intact alternate one at the end of the volume
 * is served in its place, so the volume still mounts. */
 uint32_t primary_from_alternate;
};
/* The card carries the root volume itself: the HFS+ volume header sits at
 * byte 1024 of the card and the volume covers the card from its first
 * sector.  The primary and the alternate volume header have to agree, and
 * the volume has to be a clean, non journaled HFS+ or HFSX volume.
 * IO callback returns0 only for a complete512B read; nonzero is retained in
 * work.  On failure the image is zeroed and the extent storage invalid. */
int hls_locate(const struct hls_io *,const struct hls_limits *,struct hls_work *,
               struct hls_extent *,uint32_t extent_capacity,struct hls_image *);
/* No IO; checked single-LBA translation plus remaining contiguous sector count.
 * Caller keeps successful map immutable and delegates returned LBA to realSDCC2.
 */
int hls_translate(const struct hls_image *,const struct hls_extent *,uint32_t extent_capacity,
                  uint64_t logical_lba,uint64_t *physical_lba,uint32_t *contiguous_sectors);
/* Record the first bytes of the sectors that carry the partition tables and
 * the usual partition starts, so the layout of an unknown card can be read
 * off the panic message. */
int hls_census(const struct hls_io *,const struct hls_limits *,struct hls_work *);
#ifdef __cplusplus
}
#endif
#endif
