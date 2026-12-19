// SPDX-License-Identifier: GPL-2.0+
#include <dm/ofnode.h>
#include <malloc.h>
#include <memalign.h>
#include <ubi_uboot.h>
#include <asm/unaligned.h>

#include "hl202-stock.h"

#define HL202_PEB_SIZE		0x20000
#define HL202_VID_OFFSET	0x800
#define HL202_DATA_OFFSET	0x1000
/* Two layout PEBs, 1–9 FIP PEBs and one factory PEB precede EOF. */
#define HL202_EOF_FIRST		4
#define HL202_EOF_LAST		12

static int hl202_read(struct mtd_info *mtd, u64 ofs, size_t len, void *buf)
{
	size_t got;
	int ret;

	ret = mtd_read(mtd, ofs, len, &got, buf);
	if (ret && !mtd_is_bitflip(ret))
		return ret;
	return got == len ? 0 : -EIO;
}

static bool hl202_ec_valid(const struct ubi_ec_hdr *ec)
{
	return be32_to_cpu(ec->magic) == UBI_EC_HDR_MAGIC &&
		ec->version == UBI_VERSION &&
		be32_to_cpu(ec->vid_hdr_offset) == HL202_VID_OFFSET &&
		be32_to_cpu(ec->data_offset) == HL202_DATA_OFFSET &&
		ec->image_seq &&
		be32_to_cpu(ec->hdr_crc) == crc32(UBI_CRC32_INIT, ec,
						 UBI_EC_HDR_SIZE_CRC);
}

static int hl202_check_prefix(struct mtd_info *mtd, unsigned int end,
			      __be32 seq, u32 expected_crc)
{
	const struct ubi_vid_hdr *vid;
	const struct ubi_ec_hdr *ec;
	u32 crc = UBI_CRC32_INIT;
	unsigned int i;
	u8 *peb;
	int ret;

	peb = memalign(ARCH_DMA_MINALIGN, HL202_PEB_SIZE);
	if (!peb)
		return -ENOMEM;

	for (i = 0; i < end; i++) {
		ret = mtd_block_isbad(mtd, (u64)i * HL202_PEB_SIZE);
		if (ret) {
			ret = ret < 0 ? ret : -EIO;
			goto out;
		}
		ret = hl202_read(mtd, (u64)i * HL202_PEB_SIZE, HL202_PEB_SIZE,
				 peb);
		if (ret)
			goto out;
		ec = (const void *)peb;
		if (!hl202_ec_valid(ec) || ec->image_seq != seq ||
		    memcmp(ec->padding1, "\0\0\0", 3)) {
			ret = -EINVAL;
			goto out;
		}
		crc = crc32(crc, peb, HL202_PEB_SIZE);
	}

	/* The last protected PEB must hold factory LEB 0 (the HL2-512K data). */
	vid = (const void *)(peb + HL202_VID_OFFSET);
	if (crc != expected_crc || be32_to_cpu(vid->magic) != UBI_VID_HDR_MAGIC ||
	    vid->vol_type != UBI_VID_DYNAMIC || be32_to_cpu(vid->vol_id) != 1 ||
	    vid->lnum || memcmp(peb + HL202_DATA_OFFSET, "HL2-512K", 8))
		ret = -EINVAL;
out:
	free(peb);
	return ret;
}

int hl202_stock_cleanup(struct mtd_info *mtd)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct ubi_ec_hdr, ec, 1);
	struct erase_info erase = { .len = HL202_PEB_SIZE };
	u64 marker;
	unsigned int i, skipped = 0;
	int ret;

	if (strcmp(mtd->name, "ubi") ||
	    !ofnode_device_is_compatible(ofnode_root(), "h3c,hl202-du-c-ubi") ||
	    !mtd->parent || mtd->parent->parent || !mtd_type_is_nand(mtd) ||
	    mtd->offset != HL202_PEB_SIZE || mtd->erasesize != HL202_PEB_SIZE ||
	    mtd->writesize != HL202_VID_OFFSET ||
	    mtd->size < (HL202_EOF_LAST + 1) * HL202_PEB_SIZE)
		return 0;

	/* Existing UBI and the ordinary BL2 EOF marker do not authorize erases. */
	for (i = HL202_EOF_FIRST; i <= HL202_EOF_LAST; i++) {
		marker = (u64)i * HL202_PEB_SIZE;
		if (!hl202_read(mtd, marker, sizeof(*ec), ec) &&
		    !memcmp(ec->padding2, "HL2CLEAN", 8))
			break;
	}
	if (i > HL202_EOF_LAST)
		return 0;

	if (mtd->parent->size != mtd->offset + mtd->size ||
	    mtd->size % HL202_PEB_SIZE || !(mtd->flags & MTD_WRITEABLE) ||
	    marker + HL202_PEB_SIZE >= mtd->size) {
		puts("HL202: stock cleanup requires the writable UBI partition through NAND end\n");
		return -EINVAL;
	}

	if (!hl202_ec_valid(ec) || memcmp(ec->padding1, "EOF", 3) ||
	    get_unaligned_be32(ec->padding2 + 8) != i)
		ret = -EINVAL;
	else
		ret = hl202_check_prefix(mtd, i, ec->image_seq,
					 get_unaligned_be32(ec->padding2 + 12));
	if (ret) {
		printf("HL202: stock bootstrap/factory verification failed (%d)\n", ret);
		return ret;
	}
	ret = mtd_block_isbad(mtd, marker);
	if (ret)
		return ret < 0 ? ret : -EIO;

	printf("HL202: preserving bootstrap and factory; erasing NAND [0x%llx, 0x%llx)\n",
	       (unsigned long long)(mtd->offset + marker + HL202_PEB_SIZE),
	       (unsigned long long)mtd->parent->size);
	for (erase.addr = marker + HL202_PEB_SIZE; erase.addr < mtd->size;
	     erase.addr += HL202_PEB_SIZE) {
		ret = mtd_block_isbad(mtd, erase.addr);
		if (ret < 0)
			goto fail;
		if (ret) {
			skipped++;
			continue;
		}
		ret = mtd_erase(mtd, &erase);
		if (ret)
			goto fail;
	}

	/* Keep BL2's scan boundary and the retry marker until every erase succeeds. */
	erase.addr = marker;
	ret = mtd_erase(mtd, &erase);
	if (ret)
		goto fail;
	printf("HL202: stock NAND cleanup complete (%u bad PEBs skipped)\n", skipped);
	return 0;

fail:
	printf("HL202: stock NAND cleanup failed at 0x%llx (%d)\n",
	       (unsigned long long)(mtd->offset + erase.addr), ret);
	return ret;
}
