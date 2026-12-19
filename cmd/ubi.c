/*
 * Unsorted Block Image commands
 *
 *  Copyright (C) 2008 Samsung Electronics
 *  Kyungmin Park <kyungmin.park@samsung.com>
 *
 * Copyright 2008-2009 Stefan Roese <sr@denx.de>, DENX Software Engineering
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <command.h>
#include <env.h>
#include <exports.h>
#include <led.h>
#include <malloc.h>
#include <memalign.h>
#include <mtd.h>
#include <nand.h>
#include <onenand_uboot.h>
#include <dm/devres.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/err.h>
#include <ubi_uboot.h>
#include <linux/errno.h>
#include <jffs2/load_kernel.h>
#include <linux/log2.h>
#include <mapmem.h>

#include "hl202-stock.h"

#undef ubi_msg
#define ubi_msg(fmt, ...) printf("UBI: " fmt "\n", ##__VA_ARGS__)

/* Private own data */
static struct ubi_device *ubi;

#ifdef CONFIG_CMD_UBIFS
#include <ubifs_uboot.h>
#endif

static void display_volume_info(const struct ubi_device *ubi)
{
	int i;

	for (i = 0; i < (ubi->vtbl_slots + 1); i++) {
		if (!ubi->volumes[i])
			continue;	/* Empty record */
		ubi_dump_vol_info(ubi->volumes[i]);
	}
}

static void display_ubi_info(const struct ubi_device *ubi)
{
	ubi_msg("MTD device name:            \"%s\"", ubi->mtd->name);
	ubi_msg("MTD device size:            %llu MiB", ubi->flash_size >> 20);
	ubi_msg("physical eraseblock size:   %d bytes (%d KiB)",
			ubi->peb_size, ubi->peb_size >> 10);
	ubi_msg("logical eraseblock size:    %d bytes", ubi->leb_size);
	ubi_msg("number of good PEBs:        %d", ubi->good_peb_count);
	ubi_msg("number of bad PEBs:         %d", ubi->bad_peb_count);
	ubi_msg("smallest flash I/O unit:    %d", ubi->min_io_size);
	ubi_msg("VID header offset:          %d (aligned %d)",
			ubi->vid_hdr_offset, ubi->vid_hdr_aloffset);
	ubi_msg("data offset:                %d", ubi->leb_start);
	ubi_msg("max. allowed volumes:       %d", ubi->vtbl_slots);
	ubi_msg("wear-leveling threshold:    %d", CONFIG_MTD_UBI_WL_THRESHOLD);
	ubi_msg("number of internal volumes: %d", UBI_INT_VOL_COUNT);
	ubi_msg("number of user volumes:     %d",
			ubi->vol_count - UBI_INT_VOL_COUNT);
	ubi_msg("available PEBs:             %d", ubi->avail_pebs);
	ubi_msg("total number of reserved PEBs: %d", ubi->rsvd_pebs);
	ubi_msg("number of PEBs reserved for bad PEB handling: %d",
			ubi->beb_rsvd_pebs);
	ubi_msg("max/mean erase counter: %d/%d", ubi->max_ec, ubi->mean_ec);
}

static int ubi_info(int layout)
{
	if (layout)
		display_volume_info(ubi);
	else
		display_ubi_info(ubi);

	return 0;
}

static int ubi_list(const char *var, int numeric)
{
	size_t namelen, len, size;
	char *str, *str2;
	int i;

	if (!var) {
		for (i = 0; i < (ubi->vtbl_slots + 1); i++) {
			if (!ubi->volumes[i])
				continue;
			if (ubi->volumes[i]->vol_id >= UBI_INTERNAL_VOL_START)
				continue;
			printf("%d: %s\n",
			       ubi->volumes[i]->vol_id,
			       ubi->volumes[i]->name);
		}
		return 0;
	}

	len = 0;
	size = 16;
	str = malloc(size);
	if (!str)
		return 1;

	for (i = 0; i < (ubi->vtbl_slots + 1); i++) {
		if (!ubi->volumes[i])
			continue;
		if (ubi->volumes[i]->vol_id >= UBI_INTERNAL_VOL_START)
			continue;

		if (numeric)
			namelen = 10; /* strlen(stringify(INT_MAX)) */
		else
			namelen = strlen(ubi->volumes[i]->name);

		if (len + namelen + 1 > size) {
			size = roundup_pow_of_two(len + namelen + 1) * 2;
			str2 = realloc(str, size);
			if (!str2) {
				free(str);
				return 1;
			}
			str = str2;
		}

		if (len)
			str[len++] = ' ';

		if (numeric) {
			len += sprintf(str + len, "%d", ubi->volumes[i]->vol_id) + 1;
		} else {
			memcpy(str + len, ubi->volumes[i]->name, namelen);
			len += namelen;
			str[len] = 0;
		}
	}

	env_set(var, str);
	free(str);

	return 0;
}

static int ubi_check_volumename(const struct ubi_volume *vol, const char *name)
{
	return strcmp(vol->name, name);
}

static int ubi_check(const char *name)
{
	int i;

	for (i = 0; i < (ubi->vtbl_slots + 1); i++) {
		if (!ubi->volumes[i])
			continue;	/* Empty record */

		if (!ubi_check_volumename(ubi->volumes[i], name))
			return 0;
	}

	return 1;
}

static int verify_mkvol_req(const struct ubi_device *ubi,
			    const struct ubi_mkvol_req *req)
{
	int n, err = -EINVAL;

	if (req->bytes < 0 || req->alignment < 0 || req->vol_type < 0 ||
	    req->name_len < 0)
		goto bad;

	if ((req->vol_id < 0 || req->vol_id >= ubi->vtbl_slots) &&
	    req->vol_id != UBI_VOL_NUM_AUTO)
		goto bad;

	if (req->alignment == 0)
		goto bad;

	if (req->bytes == 0) {
		printf("No space left in UBI device!\n");
		err = -ENOMEM;
		goto bad;
	}

	if (req->vol_type != UBI_DYNAMIC_VOLUME &&
	    req->vol_type != UBI_STATIC_VOLUME)
		goto bad;

	if (req->alignment > ubi->leb_size)
		goto bad;

	n = req->alignment % ubi->min_io_size;
	if (req->alignment != 1 && n)
		goto bad;

	if (req->name_len > UBI_VOL_NAME_MAX) {
		printf("Name too long!\n");
		err = -ENAMETOOLONG;
		goto bad;
	}

	return 0;
bad:
	return err;
}

int ubi_install_guard(const char *volume)
{
	if (IS_ENABLED(CONFIG_CMD_UBI_INSTALL_GUARD) && ubi &&
	    (!strcmp(volume, "fit") || !strcmp(volume, "fip") ||
	     !strcmp(volume, "rootfs_data")) && ubi_find_volume("oem-install")) {
		printf("UBI: incomplete OEM installation; refusing operation on %s\n",
		       volume);
		return -EBUSY;
	}
	return 0;
}

int ubi_create_vol(const char *volume, int64_t size, bool dynamic, int vol_id,
		   bool skipcheck)
{
	struct ubi_mkvol_req req;
	int err;

	err = ubi_install_guard(volume);
	if (err)
		return err;

	if (dynamic)
		req.vol_type = UBI_DYNAMIC_VOLUME;
	else
		req.vol_type = UBI_STATIC_VOLUME;

	req.vol_id = vol_id;
	req.alignment = 1;

	if (size < 0)
		req.bytes = ubi->avail_pebs * ubi->leb_size;
	else
		req.bytes = size;

	strcpy(req.name, volume);
	req.name_len = strlen(volume);
	req.name[req.name_len] = '\0';
	req.flags = 0;
	if (skipcheck)
		req.flags |= UBI_VOL_SKIP_CRC_CHECK_FLG;

	/* It's duplicated at drivers/mtd/ubi/cdev.c */
	err = verify_mkvol_req(ubi, &req);
	if (err) {
		printf("verify_mkvol_req failed %d\n", err);
		return err;
	}

	/* Call real ubi create volume */
	return ubi_create_volume(ubi, &req);
}

struct ubi_volume *ubi_find_volume(const char *volume)
{
	struct ubi_volume *vol;
	int i;

	for (i = 0; i < ubi->vtbl_slots; i++) {
		vol = ubi->volumes[i];
		if (vol && !strcmp(vol->name, volume))
			return vol;
	}

	return NULL;
}

static struct ubi_volume *ubi_require_volume(const char *volume)
{
	struct ubi_volume *vol = ubi_find_volume(volume);

	if (!vol)
		printf("Volume %s not found!\n", volume);

	return vol;
}

static int __ubi_remove_vol(struct ubi_volume *vol)
{
	int err, reserved_pebs, i;

	err = ubi_install_guard(vol->name);
	if (err)
		return err;

	if (ubi->ro_mode) {
		printf("It's read-only mode\n");
		err = -EROFS;
		goto out_err;
	}

	err = ubi_change_vtbl_record(ubi, vol->vol_id, NULL);
	if (err) {
		printf("Error changing Vol tabel record err=%x\n", err);
		goto out_err;
	}
	reserved_pebs = vol->reserved_pebs;
	for (i = 0; i < vol->reserved_pebs; i++) {
		err = ubi_eba_unmap_leb(ubi, vol, i);
		if (err)
			goto out_err;
	}

	kfree(vol->eba_tbl);
	ubi->volumes[vol->vol_id]->eba_tbl = NULL;
	ubi->volumes[vol->vol_id] = NULL;

	ubi->rsvd_pebs -= reserved_pebs;
	ubi->avail_pebs += reserved_pebs;
	i = ubi->beb_rsvd_level - ubi->beb_rsvd_pebs;
	if (i > 0) {
		i = ubi->avail_pebs >= i ? i : ubi->avail_pebs;
		ubi->avail_pebs -= i;
		ubi->rsvd_pebs += i;
		ubi->beb_rsvd_pebs += i;
		if (i > 0)
			ubi_msg("reserve more %d PEBs", i);
	}
	ubi->vol_count -= 1;

	return 0;
out_err:
	ubi_err(ubi, "cannot remove volume %s, error %d", vol->name, err);
	return err;
}

int ubi_remove_vol(const char *volume)
{
	struct ubi_volume *vol;

	vol = ubi_require_volume(volume);
	if (!vol)
		return -ENODEV;

	return __ubi_remove_vol(vol);
}

static void ubi_add_rename(struct list_head *list, struct ubi_rename_entry *entry,
			   struct ubi_volume_desc *desc, struct ubi_volume *vol,
			   const char *name)
{
	entry->new_name_len = strlen(name);
	strcpy(entry->new_name, name);
	entry->remove = 0;
	desc->vol = vol;
	desc->mode = 0;
	entry->desc = desc;
	list_add_tail(&entry->list, list);
}

static int ubi_rename_vol(const char *oldname, const char *newname)
{
	struct ubi_volume *vol;
	struct ubi_rename_entry rename;
	struct ubi_volume_desc desc;
	struct list_head list;
	int err;

	/* Renaming either endpoint could otherwise bypass the install guard. */
	err = ubi_install_guard(oldname);
	if (err)
		return err;
	err = ubi_install_guard(newname);
	if (err)
		return err;

	vol = ubi_require_volume(oldname);
	if (!vol)
		return -ENODEV;

	if (!ubi_check(newname)) {
		printf("%s: volume %s already exist\n", __func__, newname);
		return -EINVAL;
	}

	if (ubi->ro_mode) {
		printf("%s: ubi device is in read-only mode\n", __func__);
		return -EROFS;
	}

	if (strlen(newname) > UBI_VOL_NAME_MAX)
		return -ENAMETOOLONG;
	INIT_LIST_HEAD(&list);
	ubi_add_rename(&list, &rename, &desc, vol, newname);

	return ubi_rename_volumes(ubi, &list);
}

#ifdef CONFIG_CMD_UBI_INSTALL_GUARD
#define OEM_DATA_LEBS 64
#define OEM_MIN_OVERLAY_LEBS 128

static bool install_test_stop(const char *stage)
{
#ifdef CONFIG_SANDBOX
	const char *stop = env_get("hl202_test_stop");

	return stop && !strcmp(stop, stage);
#else
	return false;
#endif
}

static bool install_vol_is(struct ubi_volume *vol, int type, int lebs)
{
	return vol && vol->vol_type == type && vol->alignment == 1 &&
	       !vol->skip_check && vol->reserved_pebs == lebs;
}

static int install_compare(struct ubi_volume *vol, const void *data,
			   size_t size, void *scratch)
{
	size_t off, n;
	int ret;

	if (vol->corrupted || vol->upd_marker || vol->updating ||
	    (vol->vol_type == UBI_STATIC_VOLUME && vol->used_bytes != size))
		return -EIO;

	for (off = 0; off < size; off += n) {
		n = min_t(size_t, size - off, ubi->leb_size);
		ret = ubi_volume_read(vol->name, scratch, off, n);
		if (ret)
			return ret;
		if (memcmp(scratch, (const u8 *)data + off, n))
			return -EBADMSG;
	}
	return 0;
}

static int install_stage(const char *tmp, const char *final, int lebs,
			 bool dynamic, const void *data, size_t size, void *scratch)
{
	int ret;

	if (ubi_find_volume(final))
		return install_compare(ubi_find_volume(final), data, size, scratch);
	if (!ubi_find_volume(tmp)) {
		ret = ubi_create_vol(tmp, (s64)lebs * ubi->leb_size, dynamic,
				     UBI_VOL_NUM_AUTO, false);
		if (ret)
			return ret;
	}
	ret = ubi_volume_write(tmp, data, 0, size);
	if (ret)
		return ret;
	ret = install_compare(ubi_find_volume(tmp), data, size, scratch);
	if (ret)
		return ret;
	return ubi_rename_vol(tmp, final);
}

/* The caller must attach the correct partition and validate the OEM bundle. */
int ubi_hl202_install(const void *fit, size_t fit_size,
		      const void *seed, size_t seed_size)
{
	static const char * const names[][2] = {
		{ "oem-fit.tmp", "oem-fit" }, { "oem-data.tmp", "oem-data" },
	};
	struct ubi_volume *old, *marker, *overlay, *ready, *tmp, *final;
	struct ubi_rename_entry entries[2];
	struct ubi_volume_desc desc[2];
	LIST_HEAD(renames);
	int lebs[2], budget, slots = 0, need_slots = 0, i, ret;
	void *scratch;

	if (!ubi || ubi->ro_mode || ubi->corr_peb_count || !fit_size ||
	    fit_size > ubi->flash_size || !seed_size ||
	    seed_size > (size_t)OEM_DATA_LEBS * ubi->leb_size ||
	    !ubi_find_volume("fit") || !ubi_find_volume("factory") ||
	    !ubi_find_volume("fip"))
		return -EINVAL;

	lebs[0] = DIV_ROUND_UP(fit_size, ubi->leb_size);
	lebs[1] = OEM_DATA_LEBS;
	old = ubi_find_volume("rootfs_data");
	marker = ubi_find_volume("oem-install");
	ready = ubi_find_volume("oem-ready");
	overlay = ubi_find_volume("oem-overlay.tmp");
	if (ready)
		return -EEXIST;
	if ((!!old == !!marker) ||
	    !install_vol_is(old ?: marker, UBI_DYNAMIC_VOLUME,
			    (old ?: marker)->reserved_pebs))
		return -EINVAL;

	budget = ubi->avail_pebs + (old ?: marker)->reserved_pebs - 1;
	budget -= max(0, ubi->beb_rsvd_level - ubi->beb_rsvd_pebs);
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		tmp = ubi_find_volume(names[i][0]);
		final = ubi_find_volume(names[i][1]);
		if ((tmp && final) || (old && (tmp || final)))
			return -EINVAL;
		if (tmp || final) {
			if (!install_vol_is(tmp ?: final, i ? UBI_DYNAMIC_VOLUME :
					    UBI_STATIC_VOLUME, lebs[i]))
				return -EINVAL;
		} else {
			budget -= lebs[i];
			need_slots++;
		}
	}
	if (overlay) {
		if (!marker || marker->reserved_pebs != 1 ||
		    !ubi_find_volume("oem-fit") || !ubi_find_volume("oem-data") ||
		    !install_vol_is(overlay, UBI_DYNAMIC_VOLUME, overlay->reserved_pebs) ||
		    overlay->upd_marker || overlay->updating || overlay->corrupted)
			return -EINVAL;
		budget += overlay->reserved_pebs;
	} else {
		need_slots++;
	}
	for (i = 0; i < ubi->vtbl_slots; i++)
		if (!ubi->volumes[i])
			slots++;
	if (budget < OEM_MIN_OVERLAY_LEBS || slots < need_slots)
		return -ENOSPC;

	scratch = malloc_cache_aligned(ubi->leb_size);
	if (!scratch)
		return -ENOMEM;
	if (old) {
		ret = ubi_rename_vol("rootfs_data", "oem-install");
		if (ret)
			goto out;
		marker = old;
	}
	if (install_test_stop("marker")) {
		ret = -EINTR;
		goto out;
	}
	/* Discard the original overlay, including the marker's remaining LEB. */
	desc[0].vol = marker;
	desc[0].mode = UBI_EXCLUSIVE;
	ret = ubi_resize_volume(&desc[0], 1);
	if (ret)
		goto out;
	ret = ubi_start_update(ubi, marker, 0);
	if (ret)
		goto out;
	if (install_test_stop("shrink")) {
		ret = -EINTR;
		goto out;
	}
	ret = install_stage(names[0][0], names[0][1], lebs[0], false,
			    fit, fit_size, scratch);
	if (ret)
		goto out;
	if (install_test_stop("fit")) {
		ret = -EINTR;
		goto out;
	}
	ret = install_stage(names[1][0], names[1][1], lebs[1], true,
			    seed, seed_size, scratch);
	if (ret)
		goto out;
	if (!overlay) {
		if (ubi->avail_pebs < OEM_MIN_OVERLAY_LEBS) {
			ret = -ENOSPC;
			goto out;
		}
		ret = ubi_create_vol("oem-overlay.tmp", -1, true, UBI_VOL_NUM_AUTO,
				     false);
		if (ret)
			goto out;
		overlay = ubi_find_volume("oem-overlay.tmp");
	}
	if (install_test_stop("overlay")) {
		ret = -EINTR;
		goto out;
	}
	ubi_add_rename(&renames, &entries[0], &desc[0], marker, "oem-ready");
	ubi_add_rename(&renames, &entries[1], &desc[1], overlay, "rootfs_data");
	ret = ubi_rename_volumes(ubi, &renames);
out:
	free(scratch);
	return ret;
}

static int hl202_ensure_ubi(void)
{
	if (ubi)
		return 0;
	return ubi_part("ubi", NULL);
}

int ubi_hl202_oem_is_ready(void)
{
	if (hl202_ensure_ubi())
		return 0;
	return !ubi_find_volume("oem-install") &&
	       ubi_find_volume("oem-ready") &&
	       ubi_find_volume("oem-fit") &&
	       ubi_find_volume("oem-data");
}

int ubi_hl202_update_fit(const void *fit, size_t fit_size)
{
	struct ubi_volume *old_fit;
	struct ubi_volume_desc desc;
	void *scratch;
	int lebs, ret;

	if (!ubi || ubi->ro_mode || ubi->corr_peb_count || !fit_size ||
	    fit_size > ubi->flash_size || !ubi_hl202_oem_is_ready())
		return -EINVAL;
	old_fit = ubi_find_volume("oem-fit");
	if (!old_fit || old_fit->vol_type != UBI_STATIC_VOLUME)
		return -EINVAL;
	lebs = DIV_ROUND_UP(fit_size, ubi->leb_size);
	if (lebs > old_fit->reserved_pebs + ubi->avail_pebs)
		return -ENOSPC;

	scratch = malloc_cache_aligned(ubi->leb_size);
	if (!scratch)
		return -ENOMEM;
	if (lebs != old_fit->reserved_pebs) {
		desc.vol = old_fit;
		desc.mode = UBI_EXCLUSIVE;
		ret = ubi_resize_volume(&desc, lebs);
		if (ret)
			goto out;
	}
	ret = ubi_volume_write("oem-fit", fit, 0, fit_size);
	if (ret)
		goto out;
	ret = install_compare(ubi_find_volume("oem-fit"), fit, fit_size, scratch);
out:
	free(scratch);
	return ret;
}

int ubi_hl202_has_oem_volumes(void)
{
	static const char * const vols[] = {
		"oem-install", "oem-ready", "oem-fit", "oem-data",
		"oem-fit.tmp", "oem-data.tmp", "oem-overlay.tmp",
	};
	int i;

	if (hl202_ensure_ubi())
		return 0;
	for (i = 0; i < ARRAY_SIZE(vols); i++)
		if (ubi_find_volume(vols[i]))
			return 1;
	return 0;
}

int ubi_hl202_remove_oem(void)
{
	static const char * const vols[] = {
		"oem-install", "oem-ready", "oem-fit", "oem-data",
		"oem-fit.tmp", "oem-data.tmp", "oem-overlay.tmp",
	};
	const char *val;
	int i, ret, env_dirty = 0;

	if (hl202_ensure_ubi())
		return -ENODEV;
	for (i = 0; i < ARRAY_SIZE(vols); i++) {
		if (!ubi_find_volume(vols[i]))
			continue;
		ret = ubi_remove_vol((char *)vols[i]);
		if (ret)
			return ret;
	}
	val = env_get("hl202_boot_target");
	if (val && !strcmp(val, "oem")) {
		env_set("hl202_boot_target", "openwrt");
		env_dirty = 1;
	}
	val = env_get("hl202_boot_once");
	if (val && !strcmp(val, "oem")) {
		env_set("hl202_boot_once", NULL);
		env_dirty = 1;
	}
	if (env_dirty) {
		ret = env_save();
		if (ret)
			return ret;
	}
	return 0;
}

int hl202_env_has_custom_bootcmd(void)
{
	const char *bc = env_get("bootcmd");

	if (!bc || !*bc)
		return 0;
	if (!strcmp(bc, "run check_buttons ; run boot_ubi") ||
	    !strcmp(bc, "run boot_ubi") ||
	    strstr(bc, "hl202_boot"))
		return 0;
	return 1;
}

int hl202_migrate_env(void)
{
	const char *bc, *bu, *bt, *ev;

	if (hl202_env_has_custom_bootcmd()) {
		printf("HL202: custom bootcmd detected; skipping automatic migration\n");
		return 0;
	}
	bc = env_get("bootcmd");
	bu = env_get("boot_ubi");
	bt = env_get("hl202_boot_target");
	ev = env_get("hl202_env_version");
	if (ev && !strcmp(ev, "1") && bu && !strcmp(bu, "hl202_boot") &&
	    bc && *bc && bt && *bt)
		return 0;

	if (!bc || !*bc || !strcmp(bc, "run boot_ubi"))
		env_set("bootcmd", "run check_buttons ; run boot_ubi");
	env_set("boot_ubi", "hl202_boot");
	if (!bt || !*bt)
		env_set("hl202_boot_target", "openwrt");
	env_set("hl202_env_version", "1");
	if (env_save())
		printf("HL202: warning: failed to save migrated environment\n");
	return 0;
}

int hl202_set_boot_default(const char *target)
{
	if (!target || (strcmp(target, "openwrt") && strcmp(target, "oem")))
		return -EINVAL;
	if (!strcmp(target, "oem") && !ubi_hl202_oem_is_ready())
		return -ENOENT;
	env_set("hl202_boot_target", target);
	return env_save();
}

int hl202_set_boot_once(const char *target)
{
	if (!target)
		return -EINVAL;
	if (!strcmp(target, "clear")) {
		env_set("hl202_boot_once", NULL);
		return env_save();
	}
	if (strcmp(target, "openwrt") && strcmp(target, "oem"))
		return -EINVAL;
	if (!strcmp(target, "oem") && !ubi_hl202_oem_is_ready())
		return -ENOENT;
	env_set("hl202_boot_once", target);
	return env_save();
}

static int hl202_try_boot_oem(void)
{
	const char *read_cmd, *img_cmd, *saved;
	int ret;

	if (!ubi_hl202_oem_is_ready())
		return -ENOENT;
	read_cmd = env_get("ubi_read_oem");
	if (read_cmd && *read_cmd)
		ret = run_command(read_cmd, 0);
	else
		ret = run_command("ubi part ubi && ubi read $loadaddr oem-fit && iminfo $loadaddr", 0);
	if (ret)
		return -EIO;
	saved = env_get("bootargs");
	env_set("hl202_saved_bootargs", saved);
	env_set("bootargs", NULL);
	img_cmd = env_get("boot_oem_image");
	if (img_cmd && *img_cmd)
		ret = run_command(img_cmd, 0);
	else
		ret = run_command("bootm $loadaddr#config-oem", 0);
	env_set("bootargs", env_get("hl202_saved_bootargs"));
	env_set("hl202_saved_bootargs", NULL);
	return ret ? -EIO : 0;
}

static int do_hl202_boot(struct cmd_tbl *cmdtp, int flag, int argc,
			 char *const argv[])
{
	const char *target = NULL, *once;
	char once_buf[16];
	int force_oem = 0;

	if (argc > 2)
		return CMD_RET_USAGE;
	if (argc == 2) {
		if (!strcmp(argv[1], "oem")) {
			target = "oem";
			force_oem = 1;
		} else if (!strcmp(argv[1], "openwrt")) {
			target = "openwrt";
		} else {
			return CMD_RET_USAGE;
		}
	} else {
		hl202_migrate_env();
		once = env_get("hl202_boot_once");
		target = env_get("hl202_boot_target");
		if (!target || (strcmp(target, "openwrt") && strcmp(target, "oem")))
			target = "openwrt";
		if (once && (!strcmp(once, "openwrt") || !strcmp(once, "oem"))) {
			strlcpy(once_buf, once, sizeof(once_buf));
			env_set("hl202_boot_once", NULL);
			if (env_save())
				printf("HL202: failed to clear hl202_boot_once; ignoring one-shot override\n");
			else
				target = once_buf;
		}
	}

	if (!strcmp(target, "oem")) {
		if (!hl202_try_boot_oem())
			return CMD_RET_SUCCESS;
		printf("HL202: OEM boot unavailable, trying OpenWrt\n");
		if (force_oem)
			return CMD_RET_FAILURE;
	}
	return run_command("run boot_production ; bootfailsafe ; run boot_tftp_forever", 0);
}

static int do_hl202_boot_ctl(struct cmd_tbl *cmdtp, int flag, int argc,
			     char *const argv[])
{
	int ret;

	if (argc < 2)
		return CMD_RET_USAGE;
	if (!strcmp(argv[1], "status")) {
		const char *def = env_get("hl202_boot_target") ?: "openwrt";
		const char *once = env_get("hl202_boot_once") ?: "";
		printf("default=%s once=%s oem_ready=%d custom_bootcmd=%d\n",
		       def, once, ubi_hl202_oem_is_ready(),
		       hl202_env_has_custom_bootcmd());
		return CMD_RET_SUCCESS;
	}
	if (!strcmp(argv[1], "migrate")) {
		hl202_migrate_env();
		return CMD_RET_SUCCESS;
	}
	if (!strcmp(argv[1], "remove_oem")) {
		ret = ubi_hl202_remove_oem();
		printf("HL202 remove OEM result: %d\n", ret);
		return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
	}
	if (argc != 3)
		return CMD_RET_USAGE;
	if (!strcmp(argv[1], "default")) {
		ret = hl202_set_boot_default(argv[2]);
		return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
	}
	if (!strcmp(argv[1], "once")) {
		ret = hl202_set_boot_once(argv[2]);
		return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
	}
	return CMD_RET_USAGE;
}

U_BOOT_CMD(hl202_boot, 2, 0, do_hl202_boot,
	   "HL202 dual-boot selector and runner",
	   "[openwrt|oem]");

U_BOOT_CMD(hl202_boot_ctl, 3, 0, do_hl202_boot_ctl,
	   "manage HL202 dual-boot selection and OEM removal",
	   "status | migrate | remove_oem | default <openwrt|oem> | once <openwrt|oem|clear>");

#ifdef CONFIG_SANDBOX
static int do_hl202_install_test(struct cmd_tbl *cmdtp, int flag, int argc,
				char *const argv[])
{
	unsigned long fit_size, seed_size;
	const void *fit, *seed;
	int ret;

	if (argc != 5)
		return CMD_RET_USAGE;
	fit_size = hextoul(argv[2], NULL);
	seed_size = hextoul(argv[4], NULL);
	fit = map_sysmem(hextoul(argv[1], NULL), fit_size);
	seed = map_sysmem(hextoul(argv[3], NULL), seed_size);
	ret = ubi_hl202_install(fit, fit_size, seed, seed_size);
	unmap_sysmem(seed);
	unmap_sysmem(fit);
	printf("HL202 install result: %d\n", ret);
	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(hl202_install_test, 5, 0, do_hl202_install_test,
	   "exercise HL202 install transaction on sandbox NAND",
	   "fit-address fit-size seed-address seed-size");
#endif
#endif

static int ubi_volume_continue_write(const char *volume, const void *buf,
				     size_t size)
{
	int err;
	struct ubi_volume *vol;

	err = ubi_install_guard(volume);
	if (err)
		return err;

	vol = ubi_require_volume(volume);
	if (vol == NULL)
		return -ENODEV;

	if (!vol->updating) {
		printf("UBI volume update was not initiated\n");
		return -EINVAL;
	}

	err = ubi_more_update_data(ubi, vol, buf, size);
	if (err < 0) {
		printf("Couldnt or partially wrote data\n");
		return err;
	}

	if (err) {
		size = err;

		err = ubi_check_volume(ubi, vol->vol_id);
		if (err < 0)
			return err;

		if (err) {
			ubi_warn(ubi, "volume %d on UBI device %d is corrupt",
				 vol->vol_id, ubi->ubi_num);
			vol->corrupted = 1;
		}

		vol->checked = 1;
		ubi_gluebi_updated(vol);
	}

	return 0;
}

int ubi_volume_begin_write(const char *volume, const void *buf, size_t size,
			   size_t full_size)
{
	int err;
	int rsvd_bytes;
	struct ubi_volume *vol;

	err = ubi_install_guard(volume);
	if (err)
		return err;

	vol = ubi_require_volume(volume);
	if (vol == NULL)
		return -ENODEV;

	rsvd_bytes = vol->reserved_pebs * (ubi->leb_size - vol->data_pad);
	if (size > rsvd_bytes) {
		printf("size > volume size! Aborting!\n");
		return -EINVAL;
	}

	err = ubi_start_update(ubi, vol, full_size);
	if (err < 0) {
		printf("Cannot start volume update\n");
		return err;
	}

	/* The volume is just wiped out */
	if (!full_size)
		return 0;

	return ubi_volume_continue_write(volume, buf, size);
}

static int ubi_volume_offset_write(const char *volume, const void *buf,
				   loff_t offset, size_t size)
{
	int len, tbuf_size, ret;
	u64 lnum;
	struct ubi_volume *vol;
	loff_t off = offset;
	void *tbuf;

	ret = ubi_install_guard(volume);
	if (ret)
		return ret;

	vol = ubi_require_volume(volume);
	if (!vol)
		return -ENODEV;

	if (size > vol->reserved_pebs * (ubi->leb_size - vol->data_pad))
		return -EINVAL;

	tbuf_size = vol->usable_leb_size;
	tbuf = malloc_cache_aligned(tbuf_size);
	if (!tbuf)
		return -ENOMEM;

	lnum = off;
	off = do_div(lnum, vol->usable_leb_size);

	do {
		struct ubi_volume_desc desc = {
			.vol = vol,
			.mode = UBI_READWRITE,
		};

		len = size > tbuf_size ? tbuf_size : size;
		if (off + len >= vol->usable_leb_size)
			len = vol->usable_leb_size - off;

		ret = ubi_read(&desc, (int)lnum, tbuf, 0, tbuf_size);
		if (ret) {
			pr_err("Failed to read leb %lld (%d)\n", lnum, ret);
			goto exit;
		}

		memcpy(tbuf + off, buf, len);

		ret = ubi_leb_change(&desc, (int)lnum, tbuf, tbuf_size);
		if (ret) {
			pr_err("Failed to write leb %lld (%d)\n", lnum, ret);
			goto exit;
		}

		off += len;
		if (off >= vol->usable_leb_size) {
			lnum++;
			off -= vol->usable_leb_size;
		}

		buf += len;
		size -= len;
	} while (size);

exit:
	free(tbuf);
	return ret;
}

int ubi_volume_write(const char *volume, const void *buf, loff_t offset,
		     size_t size)
{
	int ret;

	led_activity_blink();

	if (!offset)
		ret = ubi_volume_begin_write(volume, buf, size, size);
	else
		ret = ubi_volume_offset_write(volume, buf, offset, size);

	led_activity_off();

	return ret;
}

static int __ubi_volume_read(struct ubi_volume *vol, void *buf, loff_t offset,
			     size_t size)
{
	int err, lnum, off, len, tbuf_size;
	void *tbuf;
	unsigned long long tmp;
	loff_t offp = offset;
	size_t len_read;

	if (vol->updating) {
		printf("updating");
		return -EBUSY;
	}
	if (vol->upd_marker) {
		printf("damaged volume, update marker is set");
		return -EBADF;
	}
	if (offp == vol->used_bytes)
		return 0;

	if (size == 0)
		size = vol->used_bytes;

	if (vol->corrupted)
		printf("read from corrupted volume %d", vol->vol_id);
	if (offp + size > vol->used_bytes)
		size = vol->used_bytes - offp;

	tbuf_size = vol->usable_leb_size;
	if (size < tbuf_size)
		tbuf_size = ALIGN(size, ubi->min_io_size);
	tbuf = malloc_cache_aligned(tbuf_size);
	if (!tbuf) {
		printf("NO MEM\n");
		return -ENOMEM;
	}
	len = size > tbuf_size ? tbuf_size : size;

	led_activity_blink();
	tmp = offp;
	off = do_div(tmp, vol->usable_leb_size);
	lnum = tmp;
	len_read = size;
	do {
		if (off + len >= vol->usable_leb_size)
			len = vol->usable_leb_size - off;

		err = ubi_eba_read_leb(ubi, vol, lnum, tbuf, off, len, 0);
		if (err) {
			printf("read err %x\n", err);
			break;
		}
		off += len;
		if (off == vol->usable_leb_size) {
			lnum += 1;
			off -= vol->usable_leb_size;
		}

		size -= len;
		offp += len;

		memcpy(buf, tbuf, len);

		buf += len;
		len = size > tbuf_size ? tbuf_size : size;
	} while (size);

	if (!size)
		env_set_hex("filesize", len_read);

	free(tbuf);
	led_activity_off();
	return err;
}

int ubi_volume_read(const char *volume, void *buf, loff_t offset, size_t size)
{
	struct ubi_volume *vol;

	vol = ubi_require_volume(volume);
	if (!vol)
		return -ENODEV;

	return __ubi_volume_read(vol, buf, offset, size);
}

static int ubi_dev_scan(const struct mtd_info *info,
			const char *vid_header_offset)
{
	char ubi_mtd_param_buffer[80];
	int err;

	if (!vid_header_offset)
		sprintf(ubi_mtd_param_buffer, "%s", info->name);
	else
		sprintf(ubi_mtd_param_buffer, "%s,%s", info->name,
			vid_header_offset);

	err = ubi_mtd_param_parse(ubi_mtd_param_buffer, NULL);
	if (err)
		return err;

	led_activity_blink();
	err = ubi_init();
	led_activity_off();
	if (err)
		return err;

	return 0;
}

int ubi_set_skip_check(const char *volume, bool skip_check)
{
	struct ubi_vtbl_record vtbl_rec;
	struct ubi_volume *vol;

	vol = ubi_require_volume(volume);
	if (!vol)
		return -ENODEV;

	vtbl_rec = ubi->vtbl[vol->vol_id];
	if (skip_check) {
		vtbl_rec.flags |= UBI_VTBL_SKIP_CRC_CHECK_FLG;
		vol->skip_check = 1;
	} else {
		vtbl_rec.flags &= ~UBI_VTBL_SKIP_CRC_CHECK_FLG;
		vol->skip_check = 0;
	}

	return ubi_change_vtbl_record(ubi, vol->vol_id, &vtbl_rec);
}

int ubi_detach(void)
{
#ifdef CONFIG_CMD_UBIFS
	/*
	 * Automatically unmount UBIFS partition when user
	 * changes the UBI device. Otherwise the following
	 * UBIFS commands will crash.
	 */
	if (ubifs_is_mounted())
		cmd_ubifs_umount();
#endif

	/*
	 * Call ubi_exit() before re-initializing the UBI subsystem
	 */
	if (ubi)
		ubi_exit();

	ubi = NULL;

	return 0;
}

int ubi_part(const char *part_name, const char *vid_header_offset)
{
	struct mtd_info *mtd;
	int err;

	if (ubi && ubi->mtd && !strcmp(ubi->mtd->name, part_name)) {
		printf("UBI partition '%s' already selected\n", part_name);
		return 0;
	}

	ubi_detach();

	mtd_probe_devices();
	mtd = get_mtd_device_nm(part_name);
	if (IS_ERR(mtd)) {
		printf("Partition %s not found!\n", part_name);
		return -ENODEV;
	}
	if (IS_ENABLED(CONFIG_CMD_UBI_INSTALL_GUARD)) {
		err = hl202_stock_cleanup(mtd);
		if (err) {
			put_mtd_device(mtd);
			return err;
		}
	}
	put_mtd_device(mtd);

	err = ubi_dev_scan(mtd, vid_header_offset);
	if (err) {
		printf("UBI init error %d\n", err);
		printf("Please check, if the correct MTD partition is used (size big enough?)\n");
		return err;
	}

	ubi = ubi_devices[0];

	return 0;
}

static int do_ubi(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	int64_t size;
	ulong addr = 0;
	bool skipcheck = false;
	struct ubi_volume *vol;
	int ret;

	if (argc < 2)
		return CMD_RET_USAGE;

	if (strcmp(argv[1], "detach") == 0)
		return ubi_detach();

	if (strcmp(argv[1], "part") == 0) {
		const char *vid_header_offset = NULL;

		/* Print current partition */
		if (argc == 2) {
			if (!ubi) {
				printf("Error, no UBI device selected!\n");
				return CMD_RET_FAILURE;
			}

			printf("Device %d: %s, MTD partition %s\n",
			       ubi->ubi_num, ubi->ubi_name, ubi->mtd->name);
			return 0;
		}

		if (argc < 3)
			return CMD_RET_USAGE;

		if (argc > 3)
			vid_header_offset = argv[3];

		ret = ubi_part(argv[2], vid_header_offset);
		return ret ? CMD_RET_FAILURE : 0;
	}

	if ((strcmp(argv[1], "part") != 0) && !ubi) {
		printf("Error, no UBI device selected!\n");
		return CMD_RET_FAILURE;
	}

	if (strcmp(argv[1], "info") == 0) {
		int layout = 0;
		if (argc > 2 && !strncmp(argv[2], "l", 1))
			layout = 1;
		return ubi_info(layout);
	}

	if (strcmp(argv[1], "list") == 0) {
		int numeric = 0;
		if (argc >= 3 && argv[2][0] == '-') {
			if (strcmp(argv[2], "-numeric") == 0)
				numeric = 1;
			else
				return CMD_RET_USAGE;
		}
		if (!numeric && argc != 2 && argc != 3)
			return CMD_RET_USAGE;
		if (numeric && argc != 3 && argc != 4)
			return CMD_RET_USAGE;
		return ubi_list(argv[numeric ? 3 : 2], numeric);
	}

	if (strcmp(argv[1], "check") == 0) {
		if (argc > 2)
			return ubi_check(argv[2]);

		printf("Error, no volume name passed\n");
		return CMD_RET_USAGE;
	}

	if (strncmp(argv[1], "create", 6) == 0) {
		bool dynamic = true;	/* default: dynamic volume */
		int id = UBI_VOL_NUM_AUTO;

		/* Use maximum available size */
		size = 0;

		/* E.g., create volume with "skipcheck" bit set */
		if (argc == 7) {
			skipcheck = strncmp(argv[6], "--skipcheck", 11) == 0;
			argc--;
		}

		/* E.g., create volume size type vol_id */
		if (argc == 6) {
			id = simple_strtoull(argv[5], NULL, 16);
			argc--;
		}

		/* E.g., create volume size type */
		if (argc == 5) {
			if (strncmp(argv[4], "s", 1) == 0)
				dynamic = false;
			else if (strncmp(argv[4], "d", 1) != 0) {
				printf("Incorrect type\n");
				return CMD_RET_USAGE;
			}
			argc--;
		}
		/* E.g., create volume size */
		if (argc == 4) {
			if (argv[3][0] != '-')
				size = simple_strtoull(argv[3], NULL, 16);
			argc--;
		}
		/* Use maximum available size */
		if (!size) {
			size = (int64_t)ubi->avail_pebs * ubi->leb_size;
			if (size)
				printf("No size specified -> Using max size (%lld)\n",
				       size);
		}
		/* E.g., create volume */
		if (argc == 3) {
			ret = ubi_create_vol(argv[2], size, dynamic, id,
					     skipcheck);
			if (ret)
				return CMD_RET_FAILURE;

			printf("Created %s volume %s of size %lld\n",
			       dynamic ? "dynamic" : "static", argv[2], size);

			return 0;
		}
	}

	if (strncmp(argv[1], "remove", 6) == 0) {
		/* E.g., remove volume */
		if (argc == 3) {
			int vol_id;

			vol = ubi_require_volume(argv[2]);
			if (!vol)
				return CMD_RET_FAILURE;

			vol_id = vol->vol_id;

			ret = __ubi_remove_vol(vol);
			if (ret)
				return CMD_RET_FAILURE;

			printf("Removed UBI volume %s (id %d)\n", argv[2],
			       vol_id);

			return 0;
		}
	}

	if (IS_ENABLED(CONFIG_CMD_UBI_RENAME) && !strncmp(argv[1], "rename", 6)) {
		if (argc < 4) {
			printf("Please see usage\n");
			return CMD_RET_USAGE;
		}

		ret = ubi_rename_vol(argv[2], argv[3]);
		if (ret)
			return CMD_RET_FAILURE;

		printf("UBI volume %s renamed to %s\n", argv[2], argv[3]);

		return 0;
	}

	if (strncmp(argv[1], "skipcheck", 9) == 0) {
		/* E.g., change skip_check flag */
		if (argc == 4) {
			skipcheck = strncmp(argv[3], "on", 2) == 0;
			ret = ubi_set_skip_check(argv[2], skipcheck);
			if (ret)
				return CMD_RET_FAILURE;

			printf("%s skip_check on volume %s\n",
			       skipcheck ? "Set" : "Cleared", argv[2]);

			return 0;
		}
	}

	if (strncmp(argv[1], "write", 5) == 0) {
		if (argc < 5) {
			printf("Please see usage\n");
			return CMD_RET_USAGE;
		}

		addr = hextoul(argv[2], NULL);
		size = hextoul(argv[4], NULL);

		if (strlen(argv[1]) == 10 &&
		    strncmp(argv[1] + 5, ".part", 5) == 0) {
			if (argc < 6) {
				ret = ubi_volume_continue_write(argv[3],
						(void *)addr, size);
			} else {
				size_t full_size;
				full_size = hextoul(argv[5], NULL);
				ret = ubi_volume_begin_write(argv[3],
						(void *)addr, size, full_size);
			}
		} else {
			ret = ubi_volume_write(argv[3], (void *)addr, 0, size);
		}
		if (!ret) {
			printf("%lld bytes written to volume %s\n", size,
			       argv[3]);
		}

		return ret ? CMD_RET_FAILURE : 0;
	}

	if (strncmp(argv[1], "read", 4) == 0) {
		/* Existing saved environments commonly boot with 'ubi read ... fit'. */
		if (argc >= 4 && !strcmp(argv[3], "fit") &&
		    ubi_install_guard(argv[3]))
			return CMD_RET_FAILURE;
		size = 0;

		/* E.g., read volume size */
		if (argc == 5) {
			size = hextoul(argv[4], NULL);
			argc--;
		}

		/* E.g., read volume */
		if (argc == 4) {
			addr = hextoul(argv[2], NULL);
			argc--;
		}

		if (argc == 3) {
			vol = ubi_require_volume(argv[3]);
			if (!vol)
				return CMD_RET_FAILURE;

			if (!size) {
				printf("No size specified -> Using max size (%lld)\n",
				       vol->used_bytes);
				size = vol->used_bytes;
			}

			ret = __ubi_volume_read(vol, (void *)addr, 0, size);
			if (ret)
				return CMD_RET_FAILURE;

			printf("%lld bytes read from volume %s to 0x%lx\n",
			       size, argv[3], addr);

			return 0;
		}
	}

	printf("Please see usage\n");
	return CMD_RET_USAGE;
}

U_BOOT_CMD(
	ubi, 7, 1, do_ubi,
	"ubi commands",
	"detach"
		" - detach ubi from a mtd partition\n"
	"ubi part [part] [offset]\n"
		" - Show or set current partition (with optional VID"
		" header offset)\n"
	"ubi info [l[ayout]]"
		" - Display volume and ubi layout information\n"
	"ubi list [flags]"
		" - print the list of volumes\n"
	"ubi list [flags] <varname>"
		" - set environment variable to the list of volumes"
		" (flags can be -numeric)\n"
	"ubi check volumename"
		" - check if volumename exists\n"
	"ubi create[vol] volume [size] [type] [id] [--skipcheck]\n"
		" - create volume name with size ('-' for maximum"
		" available size)\n"
	"ubi write[vol] address volume size"
		" - Write volume from address with size\n"
	"ubi write.part address volume size [fullsize]\n"
		" - Write part of a volume from address\n"
	"ubi read[vol] address volume [size]"
		" - Read volume to address with size\n"
	"ubi remove[vol] volume"
		" - Remove volume\n"
#if IS_ENABLED(CONFIG_CMD_UBI_RENAME)
	"ubi rename oldname newname\n"
#endif
	"ubi skipcheck volume on/off - Set or clear skip_check flag in volume header\n"
	"[Legends]\n"
	" volume: character name\n"
	" size: specified in bytes\n"
	" type: s[tatic] or d[ynamic] (default=dynamic)"
);
