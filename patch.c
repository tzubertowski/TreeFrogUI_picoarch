#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "main.h"
#include "patch.h"
#include "util.h"

typedef int (*patch_func)(const uint8_t *in, size_t in_size,
                          const uint8_t *patch, size_t patch_size,
                          uint8_t *out, size_t *out_size);

static uint32_t crc32_table[256];

static void crc32_build_table(void) {
	uint32_t i, j;

	for (i = 0; i < array_size(crc32_table); i++) {
		crc32_table[i] = i;

		for (j = 8; j; j--) {
			crc32_table[i] = crc32_table[i] & 1
				? (crc32_table[i] >> 1) ^ 0xEDB88320
				: crc32_table[i] >> 1;
		}
	}
}

static uint32_t crc32(const uint8_t *buf, size_t len) {
	uint32_t hash = -1;

	if (crc32_table[1] == 0)
		crc32_build_table();

	while (len--) {
		int index = (uint8_t)(hash ^ *buf);
		hash = crc32_table[index] ^ (hash >> 8);
		buf++;
	}

	return ~hash;
}

enum bps_mode {
	BPS_MODE_SRC_READ,
	BPS_MODE_DST_READ,
	BPS_MODE_SRC_COPY,
	BPS_MODE_DST_COPY,
};

/* Reads a BPS variable-length number from patch[*index, end). Returns -1 when
 * the number runs past `end` or is too large to be a real offset or size. */
static int bps_decode(const uint8_t *patch, size_t end, size_t *index, uint64_t *value) {
	uint64_t data = 0, shift = 1;

	while (1) {
		uint8_t x;

		if (*index >= end)
			return -1;

		x = patch[(*index)++];
		data += (uint64_t)(x & 0x7f) * shift;
		if (x & 0x80) break;
		if (shift >= ((uint64_t)1 << 56))
			return -1;
		shift <<= 7;
		data += shift;
	}

	*value = data;
	return 0;
}

/* Same, for a value that is used as a size in memory. */
static int bps_decode_size(const uint8_t *patch, size_t end, size_t *index, size_t *value) {
	uint64_t v;

	if (bps_decode(patch, end, index, &v) || v > (uint64_t)SIZE_MAX)
		return -1;

	*value = (size_t)v;
	return 0;
}

static int patch_bps(const uint8_t *in, size_t in_size,
              const uint8_t *patch, size_t patch_size,
              uint8_t *out, size_t *out_size) {
	size_t src_size, target_size, metadata_size;
	size_t written = 0;
	int64_t src_rel_offset = 0, dst_rel_offset = 0;
	uint32_t source_hash = 0, patch_hash = 0, target_hash = 0;
	size_t i = 0;
	size_t end;
	int j = 0;

	if (patch_size < 19) {
		return -1;
	}

	/* The last 12 bytes are the three CRC32 fields; everything the decoder
	 * reads before them must stay inside [0, end). */
	end = patch_size - 12;

	i = 4; /* skip BPS1 header */

	if (bps_decode_size(patch, end, &i, &src_size)) {
		PA_ERROR("Truncated BPS patch\n");
		return -1;
	}
	if (src_size != in_size) {
		PA_ERROR("Input size does not match expected size: %d != %d\n", in_size, src_size);
		return -1;
	}

	if (bps_decode_size(patch, end, &i, &target_size)) {
		PA_ERROR("Truncated BPS patch\n");
		return -1;
	}

	if (!out) {
		*out_size = target_size;
		return 0;
	} else if (*out_size != target_size) {
		PA_ERROR("Output size does not match expected size: %d != %d\n", in_size, target_size);
		return -1;
	}

	if (bps_decode_size(patch, end, &i, &metadata_size) || metadata_size > end - i) {
		PA_ERROR("Invalid BPS metadata size\n");
		return -1;
	}
	i += metadata_size;

	while(i < end) {
		uint64_t action, raw_offset;
		size_t length;
		enum bps_mode mode;

		if (bps_decode(patch, end, &i, &action)) {
			PA_ERROR("Truncated BPS patch\n");
			return -1;
		}
		mode = action & 3;
		action = (action >> 2) + 1;

		/* Every action produces `length` bytes of output, and never more than
		 * the target holds. */
		if (action > target_size - written) {
			PA_ERROR("BPS action writes past the end of the output\n");
			return -1;
		}
		length = (size_t)action;

		switch(mode) {
		case BPS_MODE_SRC_READ:
			if (written > in_size || length > in_size - written) {
				PA_ERROR("BPS action reads past the end of the input\n");
				return -1;
			}
			memcpy(out + written, in + written, length);
			written += length;
			break;
		case BPS_MODE_DST_READ:
			if (length > end - i) {
				PA_ERROR("BPS action reads past the end of the patch\n");
				return -1;
			}
			memcpy(out + written, patch + i, length);
			i += length;
			written += length;
			break;
		case BPS_MODE_SRC_COPY:
		case BPS_MODE_DST_COPY:
		{
			int64_t offset, rel;

			if (bps_decode(patch, end, &i, &raw_offset) || (raw_offset >> 1) > 0xffffffffu) {
				PA_ERROR("Invalid BPS copy offset\n");
				return -1;
			}
			offset = (int64_t)(raw_offset >> 1);
			if (raw_offset & 1)
				offset = -offset;

			if (mode == BPS_MODE_SRC_COPY) {
				rel = src_rel_offset + offset;
				if (rel < 0 || (uint64_t)rel > in_size || length > in_size - (size_t)rel) {
					PA_ERROR("BPS copy reads outside of the input\n");
					return -1;
				}
				memcpy(out + written, in + rel, length);
				written += length;
				src_rel_offset = rel + (int64_t)length;
			} else {
				rel = dst_rel_offset + offset;
				/* Copies may overlap what they write, so go byte by byte, but
				 * the read position must start inside the written part. */
				if (rel < 0 || (uint64_t)rel >= written) {
					PA_ERROR("BPS copy reads outside of the output\n");
					return -1;
				}
				dst_rel_offset = rel + (int64_t)length;
				while (length--)
					out[written++] = out[rel++];
			}
			break;
		}
		}
	}

	if (written != target_size) {
		PA_ERROR("Did not write expected number of bytes: %d != %d\n", written, target_size);
		return -1;
	}

	for (j = 0; j < 32; j += 8) {
		source_hash |= (uint32_t)patch[i++] << j;
	}

	for (j = 0; j < 32; j += 8) {
		target_hash |= (uint32_t)patch[i++] << j;
	}

	for (j = 0; j < 32; j += 8) {
		patch_hash |= (uint32_t)patch[i++] << j;
	}

	if (source_hash != crc32(in, in_size)) {
		PA_ERROR("Input hash did not match: 0x%X != 0x%X\n", source_hash, crc32(in, in_size));
		return -1;
	}

	if (target_hash != crc32(out, *out_size)) {
		PA_ERROR("Output hash did not match: 0x%X != 0x%X\n", target_hash, crc32(out, *out_size));
		return -1;
	}

	if (patch_hash != crc32(patch, patch_size - 4)) {
		PA_ERROR("Patch hash did not match: 0x%X != 0x%X\n", patch_hash, crc32(patch, patch_size));
		return -1;
	}

	return 0;
}

static int patch_ips(const uint8_t *in, size_t in_size,
              const uint8_t *patch, size_t patch_size,
              uint8_t *out, size_t *out_size) {
	int i = 0;
	int ret = -1;
	uint32_t offset = 0;
	uint16_t len = 0;

	/* Needs at last PATCH and EOF */
	if (patch_size < 8)
		return -1;

	if (out == NULL && !strncmp((const char *)&patch[patch_size - 6], "EOF", 3)) {
		i = patch_size - 3;
		*out_size  = patch[i++] << 16;
		*out_size |= patch[i++] << 8;
		*out_size |= patch[i++];
		return 0;
	}

	i = 5; /* Skip PATCH header */

	while (i <= patch_size - 3) {
		offset  = patch[i++] << 16;
		offset |= patch[i++] << 8;
		offset |= patch[i++];
		
		if (offset == 0x454f46) {
			ret = 0;
			break;
		} else if (i <= patch_size - 2) {
			len  = patch[i++] << 8;
			len |= patch[i++];

			if (len) {
				/* Compare against what is left: `patch_size - len` wraps
				 * around when the record is longer than the whole patch. */
				if (len > patch_size - i)
					break;

				if (out) {
					size_t k;
					for (k = 0; k < len && offset + k < *out_size; k++)
						out[offset + k] = patch[i + k];
				}
				/* Always skip the whole record, also when its tail did not
				 * fit in the output, or the next record is read mid-data. */
				i += len;
			} else if (i <= patch_size - 3) { /* RLE */
				len  = patch[i++] << 8;
				len |= patch[i++];

				if (out) {
					while (len-- && offset < *out_size) {
						out[offset++] = patch[i];
					}
				}
				i++;
			} else {
				break;
			}

			if (!out && *out_size < offset + len)
				*out_size = offset + len;
		}
	}

	if (!out) {
		if (ret) {
			*out_size = 0;
		} else if (*out_size < in_size) {
			*out_size = in_size;
		}
	}

	return ret;
}

int patch(const void *in, size_t in_size,
          const uint8_t *patch, size_t patch_size,
          void **out, size_t *out_size) {
	int ret = -1;
	patch_func patch_apply;

	if (patch_size >= 8 && !strncmp((const char *)patch, "PATCH", sizeof("PATCH") - 1)) {
		patch_apply = patch_ips;
	} else if (patch_size >= 19 && !strncmp((const char *)patch, "BPS1", sizeof("BPS1") - 1)) {
		patch_apply = patch_bps;
	} else {
		PA_ERROR("Couldn't detect format of patch\n");
		goto finish;
	}

	if (patch_apply(in, in_size, patch, patch_size, NULL, out_size)) {
		PA_ERROR("Couldn't calculate output file size\n");
		goto finish;
	}

	if (*out_size == 0) {
		goto finish;
	}

	*out = (uint8_t *)calloc(*out_size, sizeof(uint8_t));
	if (!*out) {
		PA_ERROR("Couldn't allocate memory for patched output\n");
		goto finish;
	}

	memcpy(*out, in, MIN(in_size, *out_size));
	
	if (patch_apply(in, in_size, patch, patch_size, *out, out_size)) {
		PA_ERROR("Error patching output\n");
		goto finish;
	}
	ret = 0;

finish:
	if (ret) {
		free(*out);
		*out = NULL;
		*out_size = 0;
	}

	return ret;
}
