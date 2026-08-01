/* $OpenBSD$ */

/*
 * Copyright (c) 2025 tizee <tizee@github.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "version-format.h"

/* Boundaries of the relative-time buckets. */
#define VERSION_MINUTE_SECS	60
#define VERSION_HOUR_SECS	3600
#define VERSION_DAY_SECS	86400
#define VERSION_WEEK_SECS	604800

/*
 * Format build as a UTC date with fmt. Falls back to "unknown" when the
 * timestamp is outside the range gmtime_r can represent: it returns NULL and
 * leaves the struct tm untouched, so formatting it anyway would print
 * whatever happened to be on the stack.
 */
static void
version_format_date(char *buf, size_t len, const char *fmt, time_t build)
{
	struct tm	tm;

	if (gmtime_r(&build, &tm) == NULL ||
	    strftime(buf, len, fmt, &tm) == 0)
		snprintf(buf, len, "unknown");
}

void
version_format_short(char *buf, size_t len, const char *base,
    const char *git_hash)
{
	if (git_hash != NULL && *git_hash != '\0')
		snprintf(buf, len, "%s+g%s", base, git_hash);
	else
		snprintf(buf, len, "%s", base);
}

void
version_format_relative(char *buf, size_t len, time_t build, time_t now)
{
	uint64_t	delta;

	if (now <= build) {
		/* Clock skew, or a build stamped in the future. */
		snprintf(buf, len, "just now");
		return;
	}

	/*
	 * Unsigned subtraction is defined on wrap, and now > build makes the
	 * result the true elapsed time; computing now - build as time_t would
	 * overflow for extreme stamps.
	 */
	delta = (uint64_t)now - (uint64_t)build;

	if (delta < VERSION_MINUTE_SECS) {
		snprintf(buf, len, "just now");
		return;
	}
	if (delta < VERSION_HOUR_SECS) {
		uint64_t	minutes = delta / VERSION_MINUTE_SECS;

		if (minutes > 1)
			snprintf(buf, len, "%llu min ago",
			    (unsigned long long)minutes);
		else
			snprintf(buf, len, "1 min ago");
		return;
	}
	if (delta < VERSION_DAY_SECS) {
		uint64_t	hours = delta / VERSION_HOUR_SECS;

		if (hours > 1)
			snprintf(buf, len, "%llu hours ago",
			    (unsigned long long)hours);
		else
			snprintf(buf, len, "1 hour ago");
		return;
	}
	if (delta < VERSION_WEEK_SECS) {
		uint64_t	days = delta / VERSION_DAY_SECS;

		if (days == 1)
			snprintf(buf, len, "yesterday");
		else
			snprintf(buf, len, "%llu days ago",
			    (unsigned long long)days);
		return;
	}

	version_format_date(buf, len, "%Y-%m-%d", build);
}

void
version_format_full(char *buf, size_t len, const char *base,
    const char *git_hash, time_t build, time_t now)
{
	char		 shortver[128];
	char		 iso[32];
	char		 rel[64];

	version_format_short(shortver, sizeof shortver, base, git_hash);

	if (git_hash == NULL || *git_hash == '\0' || build <= 0) {
		snprintf(buf, len, "%s", shortver);
		return;
	}

	version_format_date(iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", build);
	if (strcmp(iso, "unknown") == 0) {
		/* No usable date: the version alone is still worth printing. */
		snprintf(buf, len, "%s", shortver);
		return;
	}
	version_format_relative(rel, sizeof rel, build, now);

	snprintf(buf, len, "%s (released %s, %s)", shortver, iso, rel);
}
