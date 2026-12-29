/*
 * Locator for the root volume on the SD card of the Dempsey board.
 *
 * The card holds the root volume itself, without a file system container:
 * the HFS+ (or HFSX) volume header sits at byte 1024 of the volume.  The
 * volume either starts at the first sector of the card or inside a
 * partition of a GPT card; both are tried.
 */
#include "hfs_locator.h"
#include <string.h>

static uint32_t le32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static uint64_t le64(const uint8_t *p){return (uint64_t)le32(p)|((uint64_t)le32(p+4)<<32);}
static uint16_t be16(const uint8_t *p){return (uint16_t)(((uint16_t)p[0]<<8)|p[1]);}
static uint32_t be32(const uint8_t *p){return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];}
static int power2(uint32_t n){return n && !(n&(n-1));}

static int read_sector(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w,uint64_t lba,uint8_t *dst){
 if(lba>=io->sectors)return HLS_RANGE;
 if(w->reads>=lim->read_budget)return HLS_LIMIT;
 w->reads++;int r=io->read512(io->cookie,lba,dst);
 if(r){w->backend_error=r;return HLS_IO;}return HLS_OK;
}
/* A card that is marginal returns a damaged sector now and the correct one
 * a moment later.  Read the sector twice and only accept it when both
 * reads agree: a transient read error becomes a retry instead of a wrong
 * volume, and a sector that never reads back the same is reported. */
static int read_verified(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w,
                         uint64_t lba,uint8_t *dst,unsigned tries){
 for(unsigned t=0;t<tries;t++){
  int r=read_sector(io,lim,w,lba,dst);if(r)return r;
  r=read_sector(io,lim,w,lba,w->scratch);if(r)return r;
  if(!memcmp(dst,w->scratch,512))return HLS_OK;
 }
 return HLS_FORMAT;
}
/* Remember the sector that was rejected, so the caller can report why the
 * card was not accepted instead of a bare error number. */
static void probe_note(struct hls_work *w,uint64_t lba,const uint8_t *sec,int error){
 if(!w)return;
 w->probe_lba=(uint32_t)lba;w->probe_error=error;w->probe_count++;
 for(unsigned i=0;i<sizeof(w->probe_head);i++)w->probe_head[i]=sec[i];
}
/* Take a census of the first sectors of the card: the LBA and the first
 * bytes of each.  This is what makes the layout of an unknown card visible
 * in the panic message. */
static void census(struct hls_work *w,uint64_t lba,const uint8_t *sec){
 if(!w||w->census_count>=HLS_CENSUS_MAX)return;
 w->census_lba[w->census_count]=(uint32_t)lba;
 for(unsigned i=0;i<8;i++)w->census_head[w->census_count][i]=sec[i];
 w->census_count++;
}
/* The HFS+ volume header: signature, version, attributes and geometry.  A
 * clean, non journaled volume has the "unmounted" bit set and neither the
 * journaled nor the inconsistent bit, and its journal info block is empty. */
static int hfs_header(const uint8_t *h,uint64_t volume_bytes,uint32_t *block,uint32_t *total){
 uint16_t sig=be16(h),ver=be16(h+2);
 uint32_t attrs=be32(h+4),size=be32(h+40),blocks=be32(h+44),free=be32(h+48);
 if(!((sig==0x482b && ver==4)||(sig==0x4858 && ver==5)))return HLS_FORMAT;
 if(!power2(size)||size<512||size>65536||!blocks||free>blocks)return HLS_FORMAT;
 if((uint64_t)size*blocks!=volume_bytes)return HLS_FORMAT;
 if(!(attrs&0x100U)||(attrs&0x6000U)||be32(h+12))return HLS_FORMAT;
 *block=size;*total=blocks;return HLS_OK;
}
/* Look for a volume that starts at the given sector of the card.  The
 * primary volume header is at byte 1024 of the volume, the alternate one at
 * the end of it. */
static int locate_at(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w,
                     struct hls_extent *ext,uint32_t cap,uint64_t start,struct hls_image *out){
 if(start+8>io->sectors)return HLS_RANGE;
 if(cap<1)return HLS_ARGUMENT;
 int r=read_verified(io,lim,w,start+2,w->primary,3);
 if(r){probe_note(w,start+2,w->primary,r);return r;}
 uint64_t volume_bytes=(uint64_t)be32(w->primary+40)*be32(w->primary+44);
 uint16_t sig=be16(w->primary);
 if((sig!=0x482b&&sig!=0x4858)||!volume_bytes||(volume_bytes&511U)){
  /* The header at byte 1024 is not a volume header.  The volume can still
   * be there with its primary header destroyed - a partition table written
   * over the volume does that - and then its alternate header at the end of
   * the volume survives.  The expected volume size gives that end. */
  if(lim->expected_volume_bytes&&!(lim->expected_volume_bytes&511U)){
   uint64_t sectors=lim->expected_volume_bytes/512ULL;
   if(sectors>=8&&start+sectors<=io->sectors){
    uint64_t alt=start+sectors-2;
    if(read_verified(io,lim,w,alt,w->alternate,3)==HLS_OK){
     uint32_t block=0,total=0;
     if(hfs_header(w->alternate,lim->expected_volume_bytes,&block,&total)==HLS_OK){
      /* The volume is there, only its primary header is gone.  Map it and
       * let the caller serve the alternate header in its place. */
      struct hls_image image;memset(&image,0,sizeof(image));
      image.file_bytes=lim->expected_volume_bytes;image.image_sectors=(uint32_t)sectors;
      image.card_sectors=io->sectors;image.partition_lba=start;image.partition_sectors=sectors;
      image.data_lba=start;
      image.hfs_block_bytes=block;image.hfs_blocks=total;
      image.hfs_signature=be16(w->alternate);image.hfs_version=be16(w->alternate+2);
      image.magic=HLS_IMAGE_MAGIC;image.extent_count=1;
      image.primary_from_alternate=1;
      ext[0]=(struct hls_extent){start,0,(uint32_t)sectors};
      w->alternate_lba=(uint32_t)alt;
      *out=image;return HLS_OK;
     }
    }
   }
  }
  probe_note(w,start+2,w->primary,HLS_FORMAT);
  return HLS_FORMAT;
 }
 uint64_t volume_sectors=volume_bytes/512ULL;
 if(volume_sectors<8||start+volume_sectors>io->sectors){
  probe_note(w,start+2,w->primary,HLS_RANGE);return HLS_RANGE;
 }
 uint32_t block=0,total=0;
 r=hfs_header(w->primary,volume_bytes,&block,&total);
 if(r){probe_note(w,start+2,w->primary,r);return r;}
 /* The alternate volume header is at the end of the volume. */
 r=read_verified(io,lim,w,start+volume_sectors-2,w->alternate,3);
 if(r){probe_note(w,start+volume_sectors-2,w->alternate,r);return r;}
 uint32_t ab=0,at=0;
 r=hfs_header(w->alternate,volume_bytes,&ab,&at);
 if(r){probe_note(w,start+volume_sectors-2,w->alternate,r);return r;}
 if(block!=ab||total!=at||be16(w->primary)!=be16(w->alternate)||be16(w->primary+2)!=be16(w->alternate+2)){
  probe_note(w,start+volume_sectors-2,w->alternate,HLS_FORMAT);return HLS_FORMAT;
 }
 if(lim->expected_volume_bytes&&volume_bytes!=lim->expected_volume_bytes){
  probe_note(w,start+2,w->primary,HLS_FORMAT);return HLS_FORMAT;
 }
 struct hls_image image;memset(&image,0,sizeof(image));
 image.file_bytes=volume_bytes;image.image_sectors=(uint32_t)volume_sectors;
 image.card_sectors=io->sectors;image.partition_lba=start;image.partition_sectors=volume_sectors;
 image.data_lba=start;
 image.hfs_block_bytes=block;image.hfs_blocks=total;
 image.hfs_signature=be16(w->primary);image.hfs_version=be16(w->primary+2);
 image.magic=HLS_IMAGE_MAGIC;image.extent_count=1;
 ext[0]=(struct hls_extent){start,0,(uint32_t)volume_sectors};
 *out=image;return HLS_OK;
}
/* The partitions of a GPT card.  The header lives at LBA 1 of the disk; the
 * LBA unit of a disk is its logical sector size, which can be larger than
 * the 512 byte blocks this driver reads, so the header is looked for at the
 * first multiples of 512 bytes and the addresses are scaled accordingly. */
static unsigned gpt_starts(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w,uint64_t *starts,unsigned max){
 static const uint64_t candidates[]={1,2,4,8,16};
 uint64_t scale=0;
 const uint8_t *h=0;
 for(unsigned ci=0;ci<sizeof(candidates)/sizeof(candidates[0]);ci++){
  uint64_t hdr=candidates[ci];
  if(hdr>=io->sectors)break;
  int r=read_sector(io,lim,w,hdr,w->alternate);if(r)break;
  if(memcmp(w->alternate,"EFI PART",8))continue;
  scale=hdr;h=w->alternate;break;
 }
 if(!h)return 0;
 uint64_t entries=le64(h+72);uint32_t number=le32(h+80),esize=le32(h+84);
 if(!number||number>128||esize<128||esize>512||entries*scale>=io->sectors)return 0;
 unsigned n=0;uint64_t cached=UINT64_MAX;
 for(uint32_t i=0;i<number&&n<max;i++){
  uint64_t off=(uint64_t)i*esize,lba=entries*scale+(off>>9);unsigned pos=(unsigned)(off&511U);
  if(pos+esize>512)continue;
  if(lba!=cached){int r=read_sector(io,lim,w,lba,w->primary);if(r)break;cached=lba;}
  const uint8_t *e=w->primary+pos;
  int used=0;for(unsigned k=0;k<16;k++)if(e[k])used=1;
  if(!used)continue;
  uint64_t first=le64(e+32),last=le64(e+40);
  if(first>=io->sectors||last<first)continue;
  starts[n++]=first*scale;
 }
 return n;
}
int hls_locate(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w,
               struct hls_extent *ext,uint32_t cap,struct hls_image *out){
 if(!io||!lim||!w||!ext||!out||!io->read512||!io->sectors||!lim->read_budget||!cap)return HLS_ARGUMENT;
 memset(w,0,sizeof(*w));
 memset(out,0,sizeof(*out));
 int r=locate_at(io,lim,w,ext,cap,0,out);
 if(r==HLS_OK||r==HLS_HEADER_OVERWRITTEN)return r;
 /* The volume can sit in a partition of a partitioned card. */
 uint64_t starts[HLS_CENSUS_MAX];
 unsigned n=gpt_starts(io,lim,w,starts,HLS_CENSUS_MAX);
 for(unsigned i=0;i<n;i++){
  r=locate_at(io,lim,w,ext,cap,starts[i],out);
  if(r==HLS_OK||r==HLS_HEADER_OVERWRITTEN)return r;
 }
 /* Cards that were partitioned without a partition table use a fixed
  * alignment for the first partition. */
 static const uint64_t aligned[]={2048,4096,8192,10240,10272,65536};
 for(unsigned i=0;i<sizeof(aligned)/sizeof(aligned[0]);i++){
  r=locate_at(io,lim,w,ext,cap,aligned[i],out);
  if(r==HLS_OK||r==HLS_HEADER_OVERWRITTEN)return r;
 }
 /* Some cards carry the volume at an offset that is not one of the fixed
  * alignments above (for example a small leading region of empty blocks).
  * Scan a bounded prefix of the card so such a volume is still found. */
 {
  int scan_result = HLS_FORMAT;
  uint64_t scan_limit = io->sectors;
  if (scan_limit > 65536U) scan_limit = 65536U;
  for (uint64_t s = 0; s < 16384U && s < scan_limit; s++) {
   r = locate_at(io,lim,w,ext,cap,s,out);
   if (r == HLS_OK || r == HLS_HEADER_OVERWRITTEN) return r;
   if (r != HLS_RANGE) scan_result = r;
  }
  for (uint64_t s = 16384U; s < scan_limit; s += 8U) {
   r = locate_at(io,lim,w,ext,cap,s,out);
   if (r == HLS_OK || r == HLS_HEADER_OVERWRITTEN) return r;
   if (r != HLS_RANGE) scan_result = r;
  }
  r = scan_result;
 }
 /*
  * The card may hold the volume but with its primary volume header
  * overwritten: a partition table that was laid over the volume destroys the
  * header at byte 1024 while the alternate one at the end of the volume
  * survives.  Say so, it is a card that has to be written again.
  */
 if(io->sectors>8){
  int r2=read_verified(io,lim,w,2,w->primary,3);
  uint16_t sig=r2==HLS_OK?be16(w->primary):0;
  if(sig!=0x482b&&sig!=0x4858&&
     read_verified(io,lim,w,io->sectors-2,w->alternate,3)==HLS_OK){
   uint64_t volume_bytes=(uint64_t)be32(w->alternate+40)*be32(w->alternate+44);
   uint32_t block=0,total=0;
   if(volume_bytes&&!(volume_bytes&511U)&&volume_bytes<=io->sectors*512ULL&&
      hfs_header(w->alternate,volume_bytes,&block,&total)==HLS_OK){
    w->alternate_lba=(uint32_t)(io->sectors-2);
    probe_note(w,io->sectors-2,w->alternate,HLS_HEADER_OVERWRITTEN);
    return HLS_HEADER_OVERWRITTEN;
   }
  }
 }
 return r;
}
static int translate_raw(const struct hls_image *im,const struct hls_extent *ex,uint32_t cap,uint64_t logical,uint64_t *physical,uint32_t *run){
 if(!im||!ex||!physical||!run||!im->extent_count||im->extent_count>cap||logical>=im->image_sectors)return HLS_ARGUMENT;
 uint32_t lo=0,hi=im->extent_count;
 while(lo<hi){uint32_t mid=lo+(hi-lo)/2;const struct hls_extent *e=ex+mid;
  if(!e->sectors||(uint64_t)e->logical_lba+e->sectors>im->image_sectors)return HLS_RANGE;
  if(logical<e->logical_lba)hi=mid;
  else if(logical>=(uint64_t)e->logical_lba+e->sectors)lo=mid+1;
  else {uint64_t delta=logical-e->logical_lba;if(e->physical_lba>UINT64_MAX-delta)return HLS_RANGE;uint64_t p=e->physical_lba+delta;
   if(p<im->data_lba||p>=im->card_sectors||p<im->partition_lba||p-im->partition_lba>=im->partition_sectors)return HLS_RANGE;
   uint32_t available=e->sectors-(uint32_t)delta;
   if(available>im->card_sectors-p||available>im->partition_sectors-(p-im->partition_lba))return HLS_RANGE;
   *physical=p;*run=available;return HLS_OK;}
 }
 return HLS_RANGE;
}
int hls_translate(const struct hls_image *im,const struct hls_extent *ex,uint32_t cap,uint64_t logical,uint64_t *physical,uint32_t *run){
 if(!im||im->magic!=HLS_IMAGE_MAGIC||im->file_bytes!=(uint64_t)im->image_sectors*512U)return HLS_ARGUMENT;
 return translate_raw(im,ex,cap,logical,physical,run);
}
int hls_census(const struct hls_io *io,const struct hls_limits *lim,struct hls_work *w){
 static const uint64_t spots[]={0,1,2,3,8,16,2048,16384};
 if(!io||!lim||!w||!io->read512||!io->sectors)return HLS_ARGUMENT;
 w->census_count=0;
 for(unsigned i=0;i<sizeof(spots)/sizeof(spots[0]);i++){
  if(spots[i]>=io->sectors)break;
  if(read_verified(io,lim,w,spots[i],w->alternate,3)!=HLS_OK)continue;
  census(w,spots[i],w->alternate);
 }
 return HLS_OK;
}
