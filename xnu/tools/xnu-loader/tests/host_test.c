/*
 * Host side test of the two parsers the loader uses.
 *
 * The flattened device tree reader and the node list builder are the two
 * pieces that have to be exactly right, and both can be checked on a
 * workstation: this test builds a device tree with dtc, reads it back with
 * the same code the shim uses, builds the node list the kernel expects and
 * walks that node list the way pexpert/gen/device_tree.c walks it.
 *
 * Build and run: make -C tests run
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../common/xnu_fdt.h"
#include "../common/xnu_devicetree.h"
#include "../common/xnu_macho.h"

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: ");						\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

/* ------------------------------------------------------------------ */
/* The node list reader, mirroring pexpert/gen/device_tree.c            */
/* ------------------------------------------------------------------ */

struct dt_prop {
	char name[32];
	uint32_t length;
};

static struct dt_prop *next_prop(struct dt_prop *p)
{
	return (struct dt_prop *)((char *)p + sizeof(struct dt_prop) +
	    ((p->length + 3) & ~3U));
}

struct dt_node {
	uint32_t nProperties;
	uint32_t nChildren;
};

static struct dt_prop *skip_properties(struct dt_node *node)
{
	struct dt_prop *prop;

	if (!node || node->nProperties == 0)
		return NULL;
	prop = (struct dt_prop *)(node + 1);
	for (uint32_t k = 0; k < node->nProperties; k++)
		prop = next_prop(prop);
	return prop;
}

static struct dt_node *skip_tree(struct dt_node *node)
{
	struct dt_node *entry = (struct dt_node *)skip_properties(node);

	if (!entry)
		return NULL;
	for (uint32_t k = 0; k < node->nChildren; k++)
		entry = skip_tree(entry);
	return entry;
}

static struct dt_node *find_child(struct dt_node *parent, const char *name)
{
	struct dt_node *child;
	uint32_t index = 1;

	if (parent->nChildren == 0)
		return NULL;
	child = (struct dt_node *)(void *)skip_properties(parent);
	while (1) {
		struct dt_prop *prop = (struct dt_prop *)(child + 1);

		if (prop->length == 0 || strcmp(prop->name, "name") != 0)
			break;
		if (strcmp((const char *)(prop + 1), name) == 0)
			return child;
		if (index >= parent->nChildren)
			break;
		child = skip_tree(child);
		index++;
	}
	return NULL;
}

static const char *get_string(struct dt_node *node, const char *name)
{
	struct dt_prop *prop = (struct dt_prop *)(node + 1);

	for (uint32_t k = 0; k < node->nProperties; k++) {
		if (strcmp(prop->name, name) == 0)
			return (const char *)(prop + 1);
		prop = next_prop(prop);
	}
	return NULL;
}

static const void *get_bytes(struct dt_node *node, const char *name, uint32_t *lenp)
{
	struct dt_prop *prop = (struct dt_prop *)(node + 1);

	for (uint32_t k = 0; k < node->nProperties; k++) {
		if (strcmp(prop->name, name) == 0) {
			if (lenp)
				*lenp = prop->length;
			return prop + 1;
		}
		prop = next_prop(prop);
	}
	return NULL;
}

static uint32_t get_u32(struct dt_node *node, const char *name, uint32_t *out)
{
	struct dt_prop *prop = (struct dt_prop *)(node + 1);

	for (uint32_t k = 0; k < node->nProperties; k++) {
		if (strcmp(prop->name, name) == 0) {
			memcpy(out, prop + 1, sizeof(uint32_t));
			return 1;
		}
		prop = next_prop(prop);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* The Mach-O reader                                                     */
/* ------------------------------------------------------------------ */

/*
 * Build a Mach-O like the kernel build produces: one segment linked at the
 * virtual base and an initial thread state that holds the entry point.
 */
static uint32_t build_macho(uint32_t *buffer, uint32_t buffer_size)
{
	struct xnu_macho_header *hdr = (struct xnu_macho_header *)buffer;
	struct xnu_segment_command *seg;
	struct xnu_thread_command *th;
	uint32_t offset = sizeof(*hdr);
	uint32_t text_size = 0x1000;

	memset(buffer, 0, buffer_size);

	hdr->magic = XNU_MH_MAGIC;
	hdr->cputype = 12;		/* CPU_TYPE_ARM */
	hdr->filetype = 2;		/* MH_EXECUTE */
	hdr->ncmds = 2;
	hdr->sizeofcmds = sizeof(*seg) + sizeof(*th);

	seg = (struct xnu_segment_command *)(void *)((char *)buffer + offset);
	seg->cmd = XNU_LC_SEGMENT;
	seg->cmdsize = sizeof(*seg);
	strcpy(seg->segname, "__TEXT");
	seg->vmaddr = 0x80000000;
	seg->vmsize = 0x2000;
	seg->fileoff = sizeof(*hdr) + sizeof(*seg) + sizeof(*th);
	seg->filesize = text_size;
	offset += sizeof(*seg);

	th = (struct xnu_thread_command *)(void *)((char *)buffer + offset);
	th->cmd = XNU_LC_UNIXTHREAD;
	th->cmdsize = sizeof(*th);
	th->flavor = XNU_THREAD_STATE_FLAVOR_ARM32;
	th->count = 17;
	th->pc = 0x80000040;
	offset += sizeof(*th);

	return offset + text_size;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
	const char *dtb_path = argc > 1 ? argv[1] : "test.dtb";
	FILE *f;
	long size;
	uint32_t *dtb;
	struct xnu_fdt fdt;
	uint32_t initrd_start = 0, initrd_end = 0, value = 0;
	const char *bootargs;
	static char buffer[0x4000];
	uint32_t dt_size;
	struct dt_node *root, *chosen, *memory;

	f = fopen(dtb_path, "rb");
	if (!f) {
		printf("FAIL: cannot open %s\n", dtb_path);
		return 1;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	dtb = (uint32_t *)malloc((size_t)size);
	if (fread(dtb, 1, (size_t)size, f) != (size_t)size) {
		printf("FAIL: short read\n");
		return 1;
	}
	fclose(f);

	/* The reader the shim uses. */
	CHECK(xnu_fdt_check(dtb, &fdt), "fdt magic");
	CHECK(xnu_fdt_prop_u32(&fdt, "/chosen", "linux,initrd-start", &initrd_start),
	    "linux,initrd-start");
	CHECK(xnu_fdt_prop_u32(&fdt, "/chosen", "linux,initrd-end", &initrd_end),
	    "linux,initrd-end");
	CHECK(initrd_start == 0x02200000, "initrd start 0x%x", initrd_start);
	CHECK(initrd_end == 0x03200000, "initrd end 0x%x", initrd_end);
	CHECK(xnu_fdt_prop_u32(&fdt, "/chosen", "debug-enabled", &value) && value == 1,
	    "debug-enabled");
	bootargs = (const char *)xnu_fdt_find(&fdt, "/chosen", "bootargs", NULL);
	CHECK(bootargs && strstr(bootargs, "debug=0x14e") != NULL,
	    "bootargs \"%s\"", bootargs ? bootargs : "(none)");
	CHECK(xnu_fdt_find(&fdt, "/chosen", "no-such-property", NULL) == NULL,
	    "missing property");

	/* The node list the kernel expects. */
	dt_size = xnu_dt_build(buffer, sizeof(buffer), 0x00000000, 0x03200000,
	    "debug=0x14e serial=3 -v cpus=1 rd=sd0");
	CHECK(dt_size > 0, "device tree size %u", dt_size);

	root = (struct dt_node *)buffer;
	CHECK(root->nProperties == 1, "root properties %u", root->nProperties);
	CHECK(root->nChildren == 3, "root children %u", root->nChildren);
	CHECK(strcmp(get_string(root, "name"), "/") == 0, "root name");

	chosen = find_child(root, "chosen");
	CHECK(chosen != NULL, "/chosen found");
	if (chosen) {
		CHECK(strcmp(get_string(chosen, "root-device"), "sd0a") == 0,
		    "root-device");
		CHECK(strcmp(get_string(chosen, "firmware-version"), "lk2nd-xnu") == 0,
		    "firmware-version");
		CHECK(get_u32(chosen, "debug-enabled", &value) && value == 1,
		    "debug-enabled value");
	}

	memory = find_child(root, "memory");
	CHECK(memory != NULL, "/memory found");
	if (memory) {
		uint32_t reg[2] = { 0xffffffffU, 0xffffffffU };
		uint32_t len = 0;
		const void *value = get_bytes(memory, "reg", &len);

		CHECK(value != NULL && len == sizeof(reg), "reg length %u", len);
		if (value)
			memcpy(reg, value, sizeof(reg));
		CHECK(reg[0] == 0 && reg[1] == 0x03200000,
		    "reg 0x%08x 0x%08x", reg[0], reg[1]);
	}

	CHECK(find_child(root, "cpus") != NULL, "/cpus found");

	/* The Mach-O reader. */
	{
		static uint32_t macho[4096];
		struct xnu_macho_info info;
		uint32_t macho_size = build_macho(macho, sizeof(macho));

		CHECK(xnu_macho_parse(macho, macho_size, &info), "macho parse");
		CHECK(info.entry_virt == 0x80000040, "entry 0x%08x", info.entry_virt);
		CHECK(info.nsegments == 1, "segments %u", info.nsegments);
		if (info.nsegments == 1) {
			CHECK(info.segments[0].vmaddr == 0x80000000,
			    "segment vmaddr 0x%08x", info.segments[0].vmaddr);
			CHECK(info.segments[0].filesize == 0x1000,
			    "segment filesize 0x%08x", info.segments[0].filesize);
			CHECK(strcmp(info.segments[0].name, "__TEXT") == 0,
			    "segment name %s", info.segments[0].name);
		}
		/* A blob that is not a Mach-O has to be rejected. */
		CHECK(!xnu_macho_parse(macho, 8, &info), "short image rejected");
	}

	/* The real kernel image, when it is there. */
	{
		const char *path = getenv("XNU_KERNEL");
		if (path) {
			FILE *kf = fopen(path, "rb");
			static uint8_t kimage[32 * 1024 * 1024];
			struct xnu_macho_info info;
			size_t got;

			if (!kf) {
				printf("FAIL: cannot open %s\n", path);
				failures++;
			} else {
				got = fread(kimage, 1, sizeof(kimage), kf);
				fclose(kf);
				CHECK(got > 0, "kernel image read");
				CHECK(xnu_macho_parse(kimage, (uint32_t)got, &info),
				    "kernel image parsed");
				CHECK(info.entry_valid, "kernel entry found");
				CHECK(info.entry_virt >= 0x80000000 &&
				    info.entry_virt < 0x81000000,
				    "kernel entry 0x%08x", info.entry_virt);
				CHECK(info.nsegments >= 2, "kernel segments %u",
				    info.nsegments);
				if (info.nsegments >= 2) {
					CHECK(info.segments[0].vmaddr == 0x80001000,
					    "text vmaddr 0x%08x",
					    info.segments[0].vmaddr);
				}
				printf("kernel image: entry 0x%08x, %u segments\n",
				    info.entry_virt, info.nsegments);
			}
		}
	}

	if (failures == 0)
		printf("PASS: the device tree reader and the node list builder "
		       "behave as the kernel expects\n");
	return failures ? 1 : 0;
}
