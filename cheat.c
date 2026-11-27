#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cheat.h"
#include "main.h"
#include "util.h"

#define MAX_DESC_LEN 27
#define MAX_LINE_LEN 52
#define MAX_LINES 3
#define MAX_CHEATS 65536

static const char *skip_space(const char *ptr) {
	while (isspace((unsigned char)*ptr))
		++ptr;
	return ptr;
}

static size_t parse_count(FILE *file) {
	char line[512];
	while (fgets(line, sizeof(line), file)) {
		const char *ptr = line;
		if (!strncmp(ptr, "\xef\xbb\xbf", 3))
			ptr += 3;
		ptr = skip_space(ptr);
		if (!*ptr || *ptr == '#' || *ptr == ';')
			continue;
		if (strncmp(ptr, "cheats", 6))
			return 0;
		ptr = skip_space(ptr + 6);
		if (*ptr != '=')
			return 0;
		ptr = skip_space(ptr + 1);

		int quoted = *ptr == '"';
		if (quoted)
			++ptr;
		if (!isdigit((unsigned char)*ptr))
			return 0;
		char *end;
		errno = 0;
		unsigned long count = strtoul(ptr, &end, 10);
		if (errno || count > MAX_CHEATS || (quoted && *end++ != '"'))
			return 0;
		const char *tail = skip_space(end);
		return !*tail || *tail == '#' || *tail == ';' ? count : 0;
	}
	return 0;
}

static int parse_bool(const char *ptr, int *out) {
	int quoted = *ptr == '"';
	if (quoted)
		++ptr;
	const char *end;
	int value;
	if (!strncasecmp(ptr, "true", 4)) {
		value = 1;
		end = ptr + 4;
	} else if (!strncasecmp(ptr, "false", 5)) {
		value = 0;
		end = ptr + 5;
	} else {
		return -1;
	}

	if (quoted && *end++ != '"')
		return -1;
	const char *tail = skip_space(end);
	if (*tail && *tail != '#' && *tail != ';')
		return -1;
	*out = value;
	return 0;
}

static int parse_string(const char *ptr, char *buf, size_t len) {
	int index = 0;
	size_t input_len = strlen(ptr);

	buf[0] = '\0';

	if (*ptr++ != '"')
		return -1;

	while (*ptr != '\0' && *ptr != '"' && index < len - 1) {
		if (*ptr == '\\' && index < input_len - 1) {
			ptr++;
			buf[index++] = *ptr++;
		} else if (*ptr == '&' && !strncmp(ptr, "&quot;", 6)) {
			buf[index++] = '"';
			ptr += 6;
		} else {
			buf[index++] = *ptr++;
		}
	}

	if (*ptr != '"') {
		buf[0] = '\0';
		return -1;
	}

	buf[index] = '\0';
	return 0;
}

static int parse_cheats(struct cheats *cheats, FILE *file) {
	int ret = -1;
	char line[512];
	char buf[512];
	const char *ptr;

	do {
		if (!fgets(line, sizeof(line), file)) {
			ret = 0;
			break;
		}

		if (!strchr(line, '\n') && !feof(file)) {
			int ch;
			while ((ch = fgetc(file)) != '\n' && ch != EOF) {}
			PA_WARN("Cheat line too long\n");
			continue;
		}

		ptr = skip_space(line);
		if (!strncmp(ptr, "cheat", 5) && isdigit((unsigned char)ptr[5])) {
			char *field;
			unsigned long index = strtoul(ptr + 5, &field, 10);
			if (index >= cheats->count)
				continue;
			struct cheat *cheat = &cheats->cheats[index];
			const char *equals = strchr(field, '=');
			if (!equals)
				continue;
			ptr = skip_space(equals + 1);
			size_t len;

			if (!strncmp(field, "_desc", 5) && skip_space(field + 5) == equals) {
				if (!ptr || parse_string(ptr, buf, sizeof(buf))) {
					PA_WARN("Couldn't parse cheat %lu description\n", index);
					continue;
				}

				len = strlen(buf);
				if (len == 0)
					continue;

				free((char *)cheat->name);
				free((char *)cheat->info);
				cheat->info = NULL;
				cheat->name = calloc(len+1, sizeof(char));
				if (!cheat->name)
					goto finish;

				strncpy((char *)cheat->name, buf, len);
				string_truncate((char *)cheat->name, MAX_DESC_LEN);

				if (len >= MAX_DESC_LEN) {
					cheat->info = calloc(len+1, sizeof(char));
					if (!cheat->info)
						goto finish;

					strncpy((char *)cheat->info, buf, len);
					string_wrap((char *)cheat->info, MAX_LINE_LEN, MAX_LINES);
				}
			} else if (!strncmp(field, "_code", 5) && skip_space(field + 5) == equals) {
				if (!ptr || parse_string(ptr, buf, sizeof(buf))) {
					PA_WARN("Couldn't parse cheat %lu code\n", index);
					continue;
				}

				len = strlen(buf);
				if (len == 0)
					continue;

				free((char *)cheat->code);
				cheat->code = calloc(len+1, sizeof(char));
				if (!cheat->code)
					goto finish;

				strncpy((char *)cheat->code, buf, len);
			} else if (!strncmp(field, "_enable", 7) && skip_space(field + 7) == equals) {
				if (!ptr || parse_bool(ptr, &cheat->enabled)) {
					PA_WARN("Couldn't parse cheat %lu enabled\n", index);
					continue;
				}
			}
		}
	} while(1);

finish:
	return ret;
}

struct cheats *cheats_load(const char *filename) {
	int success = 0;
	struct cheats *cheats = NULL;
	FILE *file = NULL;

	file = fopen(filename, "r");
	if (!file)
		goto finish;

	PA_INFO("Loading cheats from %s\n", filename);

	cheats = calloc(1, sizeof(struct cheats));
	if (!cheats) {
		PA_ERROR("Couldn't allocate memory for cheats\n");
		goto finish;
	}

	cheats->count = parse_count(file);
	if (cheats->count <= 0) {
		PA_ERROR("Couldn't read cheat count\n");
		goto finish;
	}

	cheats->cheats = calloc(cheats->count, sizeof(struct cheat));
	if (!cheats->cheats) {
		PA_ERROR("Couldn't allocate memory for cheats\n");
		goto finish;
	}

	if (parse_cheats(cheats, file)) {
		PA_ERROR("Error reading cheats\n");
		goto finish;
	}

	/* Each menu row needs a label and a code. Skip unsupported or incomplete
	 * entries so they cannot truncate the menu or send a NULL cheat to a core. */
	size_t valid = 0;
	for (size_t i = 0; i < cheats->count; i++) {
		struct cheat *cheat = &cheats->cheats[i];
		if (cheat->name && cheat->code) {
			if (valid != i)
				cheats->cheats[valid] = *cheat;
			++valid;
		} else {
			free((char *)cheat->name);
			free((char *)cheat->info);
			free((char *)cheat->code);
		}
	}
	cheats->count = valid;
	success = valid != 0;
finish:

	if (!success) {
		cheats_free(cheats);
		cheats = NULL;
	}

	if (file)
		fclose(file);

	return cheats;
}

void cheats_free(struct cheats *cheats) {
	size_t i;
	if (cheats && cheats->cheats) {
		for (i = 0; i < cheats->count; i++) {
			struct cheat *cheat = &cheats->cheats[i];
			if (cheat) {
				free((char *)cheat->name);
				free((char *)cheat->info);
				free((char *)cheat->code);
			}
		}
		free(cheats->cheats);
	}
	free(cheats);
}
