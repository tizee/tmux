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

#include <regex.h>
#include <stdlib.h>
#include <string.h>

#include "capture-pattern.h"

/*
 * Compile a regex pattern string (with | alternations).
 * Returns 0 on success, -1 on error; capture_pattern_error() then says why.
 */
int
capture_pattern_compile(struct capture_pattern *cp, const char *pattern)
{
	int	 rc;

	cp->error[0] = '\0';

	if (pattern == NULL || *pattern == '\0') {
		cp->valid = 0;
		return (0);
	}

	rc = regcomp(&cp->re, pattern, REG_EXTENDED);
	if (rc != 0) {
		regerror(rc, &cp->re, cp->error, sizeof cp->error);
		cp->valid = 0;
		return (-1);
	}

	cp->valid = 1;
	return (0);
}

const char *
capture_pattern_error(const struct capture_pattern *cp)
{
	return (cp->error);
}

void
capture_pattern_free(struct capture_pattern *cp)
{
	if (cp->valid)
		regfree(&cp->re);
	cp->valid = 0;
}

/* One named alternation of the built-in default pattern set. */
struct capture_named_pattern {
	const char	*name;
	const char	*re;
};

static const struct capture_named_pattern capture_named_patterns[] = {
	{ "url",	 CAPTURE_PAT_URL },
	{ "email",	 CAPTURE_PAT_EMAIL },
	{ "git-sha",	 CAPTURE_PAT_GIT_SHA },
	{ "path",	 CAPTURE_PAT_PATH },
	{ "ipv4",	 CAPTURE_PAT_IPV4 },
	{ "uuid",	 CAPTURE_PAT_UUID },
	{ "hex-color",	 CAPTURE_PAT_HEX_COLOR },
	{ "mac",	 CAPTURE_PAT_MAC },
	{ "sha256",	 CAPTURE_PAT_SHA256 },
	{ "hex-address", CAPTURE_PAT_HEX_ADDRESS },
};

/*
 * Return 1 if name appears as a token in the comma-separated list, else 0.
 * Whitespace surrounding each token is ignored.
 */
static int
capture_pattern_in_list(const char *list, const char *name)
{
	const char	*p, *start;
	size_t		 namelen, toklen;

	if (list == NULL)
		return (0);
	namelen = strlen(name);
	p = list;
	while (*p != '\0') {
		while (*p == ' ' || *p == '\t' || *p == ',')
			p++;
		start = p;
		while (*p != '\0' && *p != ',')
			p++;
		toklen = (size_t)(p - start);
		while (toklen > 0 && (start[toklen - 1] == ' ' ||
		    start[toklen - 1] == '\t'))
			toklen--;
		if (toklen == namelen && strncmp(start, name, namelen) == 0)
			return (1);
	}
	return (0);
}

/*
 * Build the default pattern string from the named table, excluding any
 * categories present in the comma-separated disable list. Returns a malloc'd
 * string (empty if every category is disabled); NULL only on allocation
 * failure.
 */
char *
capture_pattern_default(const char *disable)
{
	char		*result, *tmp;
	const char	*re;
	size_t		 i, n, len, relen, need;
	int		 first;

	n = sizeof capture_named_patterns / sizeof capture_named_patterns[0];
	result = malloc(1);
	if (result == NULL)
		return (NULL);
	result[0] = '\0';
	len = 0;
	first = 1;

	for (i = 0; i < n; i++) {
		if (capture_pattern_in_list(disable,
		    capture_named_patterns[i].name))
			continue;
		re = capture_named_patterns[i].re;
		relen = strlen(re);
		need = len + (first ? 0 : 1) + relen + 1;
		tmp = realloc(result, need);
		if (tmp == NULL) {
			free(result);
			return (NULL);
		}
		result = tmp;
		if (!first)
			result[len++] = '|';
		memcpy(result + len, re, relen + 1);
		len += relen;
		first = 0;
	}
	return (result);
}

/*
 * Trim trailing characters that cannot legitimately end a URL or path. Plain
 * sentence punctuation (.,;:!?'") is always stripped. Closing brackets are
 * stripped only when unbalanced within the match, so URLs that legitimately
 * contain balanced brackets (e.g. Wikipedia "..._(disambiguation)") survive
 * while a trailing ")" from surrounding prose (e.g. "(youtube.com)") is
 * removed. Returns the adjusted end offset (relative to s).
 */
static regoff_t
capture_pattern_trim_end(const char *s, regoff_t so, regoff_t eo)
{
	char	 c, open;
	regoff_t k;
	int	 bal;

	while (eo > so) {
		c = s[eo - 1];
		if (c == '.' || c == ',' || c == ';' || c == ':' ||
		    c == '!' || c == '?' || c == '\'' || c == '"') {
			eo--;
			continue;
		}
		if (c == ')' || c == ']' || c == '}') {
			open = (c == ')') ? '(' : (c == ']') ? '[' : '{';
			bal = 0;
			for (k = so; k < eo; k++) {
				if (s[k] == open)
					bal++;
				else if (s[k] == c)
					bal--;
			}
			if (bal < 0) {
				eo--;
				continue;
			}
		}
		break;
	}
	return (eo);
}

/*
 * Match a compiled pattern against a single line of text.
 * Returns an array of matches, sets *count.
 */
struct capture_match *
capture_pattern_match_line(struct capture_pattern *cp, const char *line,
    u_int line_no, int *count)
{
	struct capture_match	*matches = NULL;
	int			 nmatches = 0;
	regmatch_t		 pmatch;
	size_t			 offset, len;

	if (!cp->valid || line == NULL) {
		*count = 0;
		return (NULL);
	}

	len = strlen(line);
	offset = 0;
	while (offset < len &&
	    regexec(&cp->re, line + offset, 1, &pmatch,
	    offset > 0 ? REG_NOTBOL : 0) == 0) {
		struct capture_match	*new_matches;
		struct capture_match	*m;
		regoff_t		 so, eo, teo;

		so = pmatch.rm_so;
		eo = pmatch.rm_eo;

		/* Skip zero-length matches to avoid infinite loop. */
		if (so == eo) {
			offset += 1;
			if (offset >= len)
				break;
			continue;
		}

		/*
		 * Strip trailing punctuation that cannot end a URL/path. Use
		 * the trimmed end for the stored match but advance past the
		 * full regex match so the stripped characters are not re-tried.
		 */
		teo = capture_pattern_trim_end(line + offset, so, eo);
		if (teo == so) {
			offset += (size_t)eo;
			continue;
		}

		new_matches = realloc(matches,
		    (size_t)(nmatches + 1) * sizeof *matches);
		if (new_matches == NULL)
			goto error;
		matches = new_matches;

		m = &matches[nmatches];
		m->sx = (u_int)(offset + (size_t)so);
		m->sy = line_no;
		m->ex = (u_int)(offset + (size_t)teo);
		m->ey = line_no;
		m->text = strndup(line + offset + (size_t)so,
		    (size_t)(teo - so));
		if (m->text == NULL)
			goto error;

		nmatches++;
		offset += (size_t)eo;
	}

	*count = nmatches;
	return (matches);

error:
	capture_match_free(matches, nmatches);
	*count = 0;
	return (NULL);
}

/*
 * Check if two matches overlap (same line, column ranges intersect).
 */
static int
capture_match_overlaps(const struct capture_match *a,
    const struct capture_match *b)
{
	if (a->sy != b->sy)
		return (0);
	if (a->ex <= b->sx || b->ex <= a->sx)
		return (0);
	return (1);
}

/*
 * Get the length of a match in columns.
 */
static u_int
capture_match_length(const struct capture_match *m)
{
	return (m->ex - m->sx);
}

/*
 * True when a is earlier on screen than b. Matches are produced row by row,
 * left to right, so this is also their original array order -- which the
 * selection below permutes and then has to restore.
 */
static int
capture_match_before(const struct capture_match *a,
    const struct capture_match *b)
{
	if (a->sy != b->sy)
		return (a->sy < b->sy);
	return (a->sx < b->sx);
}

/*
 * True when a wins against b: the longer match wins, and on equal length the
 * match earlier on screen wins.
 */
static int
capture_match_beats(const struct capture_match *a,
    const struct capture_match *b)
{
	u_int	alen = capture_match_length(a);
	u_int	blen = capture_match_length(b);

	if (alen != blen)
		return (alen > blen);
	return (capture_match_before(a, b));
}

/*
 * Order for qsort: screen order, which is also the order matches are
 * produced in and the order hint labels are assigned in.
 */
static int
capture_match_cmp(const void *av, const void *bv)
{
	const struct capture_match	*a = av, *b = bv;

	if (a->sy != b->sy)
		return (a->sy < b->sy ? -1 : 1);
	if (a->sx != b->sx)
		return (a->sx < b->sx ? -1 : 1);
	return (0);
}

/*
 * Resolve one cluster of mutually reachable overlaps, in place over
 * [from, to). Selection runs strongest-first: take the strongest undecided
 * match, drop everything it overlaps, repeat. A match may only be removed by
 * a rival that itself survives -- resolving pairwise in array order instead
 * would let a match be removed by a rival that is dropped later, silently
 * losing a selectable target that overlapped nothing else. Returns the number
 * of survivors, left at the front of the range in screen order.
 */
static int
capture_pattern_resolve_cluster(struct capture_match *matches, int from, int to)
{
	struct capture_match	 tmp;
	int			 kept = from, best, i, j;

	while (kept < to) {
		/* Strongest of the still-undecided matches. */
		best = -1;
		for (i = kept; i < to; i++) {
			if (matches[i].text == NULL)
				continue;
			if (best == -1 ||
			    capture_match_beats(&matches[i], &matches[best]))
				best = i;
		}
		if (best == -1)
			break;

		tmp = matches[kept];
		matches[kept] = matches[best];
		matches[best] = tmp;

		/* It survives, so everything it overlaps now loses. */
		for (i = kept + 1; i < to; i++) {
			if (matches[i].text == NULL)
				continue;
			if (capture_match_overlaps(&matches[kept],
			    &matches[i])) {
				free(matches[i].text);
				matches[i].text = NULL;
			}
		}
		kept++;
	}

	/* Selection ran by strength; hints are assigned in screen order. */
	for (i = from + 1; i < kept; i++) {
		tmp = matches[i];
		for (j = i; j > from &&
		    capture_match_before(&tmp, &matches[j - 1]); j--)
			matches[j] = matches[j - 1];
		matches[j] = tmp;
	}

	return (kept - from);
}

/*
 * Resolve overlapping matches.
 * Rule: longer match wins. If same length, earlier match wins.
 *
 * Sorting by screen order first makes every set of mutually overlapping
 * matches a contiguous run: if a and c overlap and b starts between them then
 * b starts before a ends, so b overlaps a too. Each such cluster is therefore
 * resolved independently, and the quadratic selection only ever runs over one
 * cluster. Disjoint input -- which is what one left-to-right scan per row
 * produces, and so what capture mode feeds this today -- costs a sort and a
 * single linear pass.
 */
void
capture_pattern_resolve_overlaps(struct capture_match *matches, int *count)
{
	int	n, i, from, kept, total;
	u_int	reach;

	n = *count;
	if (n < 2)
		return;

	qsort(matches, (size_t)n, sizeof *matches, capture_match_cmp);

	total = 0;
	from = 0;
	reach = matches[0].ex;
	for (i = 1; i <= n; i++) {
		/*
		 * The cluster ends at the first match that starts on a new row
		 * or at or after every end seen so far.
		 */
		if (i < n && matches[i].sy == matches[from].sy &&
		    matches[i].sx < reach) {
			if (matches[i].ex > reach)
				reach = matches[i].ex;
			continue;
		}

		kept = capture_pattern_resolve_cluster(matches, from, i);
		if (total != from)
			memmove(&matches[total], &matches[from],
			    (size_t)kept * sizeof *matches);
		total += kept;

		from = i;
		if (i < n)
			reach = matches[i].ex;
	}

	*count = total;
}

void
capture_match_free(struct capture_match *matches, int count)
{
	int i;

	if (matches == NULL)
		return;

	for (i = 0; i < count; i++)
		free(matches[i].text);
	free(matches);
}
