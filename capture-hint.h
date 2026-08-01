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

#ifndef CAPTURE_HINT_H
#define CAPTURE_HINT_H

/* Default hint key set (vim homerow). */
#define CAPTURE_DEFAULT_HINT_KEYS "asdfjklgh"

/* Maximum hint label length. K^4 hints is far more than a screen can hold. */
#define CAPTURE_HINT_MAX_LEN 4

/*
 * Upper bound on the alphabet: repeated characters are dropped, and a char
 * has only UCHAR_MAX + 1 distinct values, so no alphabet can exceed this.
 */
#define CAPTURE_HINT_MAX_KEYS 256

/* A single hint label. */
struct capture_hint {
	char	*label;		/* e.g. "a", "gh", "jkl" */
	int	 len;		/* length of label (1..CAPTURE_HINT_MAX_LEN) */
};

/*
 * Generate prefix-free hint labels for num_hints matches.
 * Uses the key set from keys (e.g., "asdfjklgh").
 *
 * Labels use the shortest possible prefix-free distribution: with K keys the
 * minimum length L satisfies K^(L-1) < num_hints <= K^L, and as many length
 * L-1 labels as possible are used before reserving prefixes for length L
 * labels. Labels may therefore have mixed lengths (e.g., "a" and "jk").
 *
 * Returns a malloc'd array, sets *count to num_hints on success. Returns NULL
 * (and sets *count to 0) only on bad input or if num_hints exceeds the
 * representable capacity K^CAPTURE_HINT_MAX_LEN.
 */
struct capture_hint	*capture_hint_generate(int, const char *, int *);
void			 capture_hint_free(struct capture_hint *, int);

/* What the keys typed so far mean. */
enum capture_hint_match {
	CAPTURE_HINT_MATCH_NONE,	/* no label starts with this */
	CAPTURE_HINT_MATCH_PREFIX,	/* at least one label continues */
	CAPTURE_HINT_MATCH_EXACT	/* one label is complete */
};

/* The keys typed so far towards a hint label. */
struct capture_hint_input {
	char	buf[CAPTURE_HINT_MAX_LEN];
	int	len;
};

/* Forget the keys typed so far. */
void	capture_hint_input_reset(struct capture_hint_input *);

/*
 * Append key to the typed sequence and say what it now matches. On an exact
 * match the hint index is written to the out parameter and the sequence is
 * reset; on no match the sequence is reset too, so the next key starts fresh.
 *
 * A key arriving when the sequence is already as long as the longest possible
 * label starts a new sequence rather than being discarded.
 */
enum capture_hint_match	 capture_hint_input_feed(struct capture_hint_input *,
			     int *, const struct capture_hint *, int, char);

#endif /* CAPTURE_HINT_H */
