#include "prefs.h"

#define MAX_WORD_LENGTH 31

void pic_default_prefs(struct PicPrefs *p)
{
	p->path = A314PIC_PATH_AUTO;
	p->depth = PIC_AUTO;
	p->dither = A314PIC_DITHER_FS;
	p->full_quality = 0;
	p->ham = 0;
	p->lz4 = 1;
	p->pi_path = 1;
	p->polled = 1;
	p->linked = 1;
	p->lock_screen = PIC_AUTO;
	p->max_width = 8192;
	p->max_height = 8192;
	p->mem_share = 50;
	p->staging_kb = 12;
	p->hello_timeout = 15;
	p->timeout = 60;
	p->background = 0;
}

static char lower(char c)
{
	return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int same(const char *a, const char *b)
{
	while (*a && lower(*a) == lower(*b))
	{
		a++;
		b++;
	}
	return !*a && !*b;
}

/* A decimal number within [min, max]. */
static int number(const char *s, ULONG min, ULONG max, ULONG *result)
{
	ULONG value = 0;

	if (!*s)
		return 0;
	for (; *s; s++)
	{
		if (*s < '0' || *s > '9' || value > 100000UL)
			return 0;
		value = value * 10 + (*s - '0');
	}
	if (value < min || value > max)
		return 0;
	*result = value;
	return 1;
}

static int hex_color(const char *s, ULONG *result)
{
	ULONG value = 0;
	int i;

	for (i = 0; i < 6; i++)
	{
		char c = lower(s[i]);
		int digit;

		if (c >= '0' && c <= '9')
			digit = c - '0';
		else if (c >= 'a' && c <= 'f')
			digit = c - 'a' + 10;
		else
			return 0;
		value = value << 4 | digit;
	}
	if (s[6])
		return 0;
	*result = value;
	return 1;
}

static int choice(const char *s, const char *const *names, UBYTE *result)
{
	int i;

	for (i = 0; names[i]; i++)
	{
		if (same(s, names[i]))
		{
			*result = (UBYTE)i;
			return 1;
		}
	}
	return 0;
}

static int boolean(const char *s, UBYTE *result)
{
	if (same(s, "yes") || same(s, "on") || same(s, "1"))
		*result = 1;
	else if (same(s, "no") || same(s, "off") || same(s, "0"))
		*result = 0;
	else
		return 0;
	return 1;
}

static const char *const path_names[] =
	{ "auto", "planar", "chunky", "rgb565", "rgb24", "argb", 0 };
static const char *const dither_names[] = { "none", "ordered", "fs", 0 };
static const char *const quality_names[] = { "normal", "full", 0 };

int pic_set_pref(struct PicPrefs *p, const char *key, const char *value)
{
	ULONG n;

	if (same(key, "path"))
		return choice(value, path_names, &p->path);
	if (same(key, "dither"))
		return choice(value, dither_names, &p->dither);
	if (same(key, "quality"))
		return choice(value, quality_names, &p->full_quality);
	if (same(key, "lz4"))
		return boolean(value, &p->lz4);
	if (same(key, "pipath"))
		return boolean(value, &p->pi_path);
	if (same(key, "polled"))
		return boolean(value, &p->polled);
	if (same(key, "linked"))
		return boolean(value, &p->linked);
	if (same(key, "depth"))
	{
		if (same(value, "auto"))
			p->depth = PIC_AUTO;
		else if (number(value, 1, 8, &n))
			p->depth = (UBYTE)n;
		else
			return 0;
		return 1;
	}
	if (same(key, "locktoscreen"))
	{
		if (same(value, "auto"))
		{
			p->lock_screen = PIC_AUTO;
			return 1;
		}
		return boolean(value, &p->lock_screen);
	}
	if (same(key, "ham"))
	{
		if (same(value, "6") || same(value, "8"))
			p->ham = (UBYTE)(value[0] - '0');
		else if (same(value, "no") || same(value, "off") ||
			 same(value, "0"))
			p->ham = 0;
		else
			return 0;
		return 1;
	}
	if (same(key, "background"))
		return hex_color(value, &p->background);

	if (same(key, "maxwidth") && number(value, 0, 32767, &n))
		p->max_width = (UWORD)n;
	else if (same(key, "maxheight") && number(value, 0, 32767, &n))
		p->max_height = (UWORD)n;
	else if (same(key, "memshare") && number(value, 1, 100, &n))
		p->mem_share = (UWORD)n;
	else if (same(key, "stagingkb") && number(value, 1, 14, &n))
		p->staging_kb = (UWORD)n;
	else if (same(key, "hellotimeout") && number(value, 1, 600, &n))
		p->hello_timeout = (UWORD)n;
	else if (same(key, "timeout") && number(value, 1, 600, &n))
		p->timeout = (UWORD)n;
	else
		return 0;
	return 1;
}

static int is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

/* Copies the trimmed text [from, to) into word. Returns 0 if too long. */
static int copy_word(char *word, const char *from, const char *to)
{
	int n = 0;

	while (from < to && is_space(*from))
		from++;
	while (to > from && is_space(to[-1]))
		to--;
	if (to - from > MAX_WORD_LENGTH)
		return 0;
	while (from < to)
		word[n++] = *from++;
	word[n] = 0;
	return 1;
}

int pic_parse_prefs(struct PicPrefs *prefs, const char *text, ULONG length)
{
	const char *end = text + length;
	int ignored = 0;

	while (text < end)
	{
		const char *line_end = text;
		const char *used_end;
		const char *equals = 0;
		const char *p;
		char key[MAX_WORD_LENGTH + 1];
		char value[MAX_WORD_LENGTH + 1];

		while (line_end < end && *line_end != '\n')
			line_end++;
		for (used_end = text; used_end < line_end; used_end++)
			if (*used_end == ';' || *used_end == '#')
				break;
		for (p = text; p < used_end && !equals; p++)
			if (*p == '=')
				equals = p;

		if (equals)
		{
			if (!copy_word(key, text, equals) ||
			    !copy_word(value, equals + 1, used_end) ||
			    !pic_set_pref(prefs, key, value))
				ignored++;
		}
		else
		{
			for (p = text; p < used_end; p++)
			{
				if (!is_space(*p))
				{
					ignored++;
					break;
				}
			}
		}
		text = line_end + 1;
	}
	return ignored;
}

/* percent of bytes, without overflowing or returning "no limit". */
static ULONG share(ULONG bytes, UWORD percent)
{
	ULONG result = bytes / 100 * percent;

	return result ? result : 1;
}

const UBYTE *pic_make_params(struct A314PicParams *p,
			     const struct PicPrefs *prefs,
			     const struct PicTarget *t)
{
	const UBYTE *locked = 0;
	UBYTE max_depth = t->aga || t->rtg ? 8 : 5;
	UBYTE depth;
	int lock;
	int v43 = t->picture_version >= 43 && !t->animation;
	UBYTE ham = prefs->ham;
	ULONG i;

	for (i = 0; i < sizeof(*p); i++)
		((UBYTE *)p)[i] = 0;

	p->max_width = prefs->max_width;
	p->max_height = prefs->max_height;
	/* Planar bitmaps live in chip memory; the others mostly do not. */
	p->max_planar_bytes = share(t->chip_free, prefs->mem_share);
	p->max_deep_bytes = share(t->fast_free ? t->fast_free : t->chip_free,
				  prefs->mem_share);
	p->path = prefs->path;
	p->dither = prefs->dither;
	p->background = prefs->background;
	p->screen_depth = t->screen_depth;
	if (t->animation)
	{
		/*
		 * animation.datatype holds about a dozen frames as bitmaps;
		 * all of them are kept in fast memory.
		 */
		p->max_planar_bytes = share(t->chip_free / 12,
					    prefs->mem_share);
	}

	/* HAM needs planes shown directly by the chip set. */
	if (t->rtg || t->animation || (ham == 8 && !t->aga))
		ham = 0;

	/* Dithering to the screen's own colours beats a later remap. */
	if (prefs->lock_screen == PIC_AUTO)
		lock = !t->rtg && !ham;
	else
		lock = prefs->lock_screen && !ham;
	lock = lock && t->palette && t->screen_depth <= 8 && t->ncolors;

	if (ham)
		depth = ham;
	else if (prefs->depth != PIC_AUTO)
		depth = prefs->depth;
	else if (lock)
		depth = t->screen_depth;
	else
		depth = max_depth;
	if (!ham && !t->rtg && !t->aga && depth > 5)
		depth = 5;
	p->depth = depth ? depth : 1;

	if (lock)
	{
		ULONG n = t->ncolors;

		if (n > (1UL << p->depth))
			n = 1UL << p->depth;
		p->palette_mode = A314PIC_PALETTE_LOCKED;
		p->ncolors = (UWORD)n;
		locked = t->palette;
	}

	if (v43)
		p->flags |= A314PIC_P_V43 | A314PIC_P_ALPHA;
	if (t->rtg)
		p->flags |= A314PIC_P_RTG;
	if (prefs->full_quality)
		p->flags |= A314PIC_P_FULL_QUALITY;
	if (!lock && !ham && !t->animation)
		p->flags |= A314PIC_P_KEEP_TRANSP;
	if (prefs->lz4)
		p->flags |= A314PIC_P_LZ4;
	if (t->animation)
	{
		p->flags |= A314PIC_P_ANIM;
		p->path = A314PIC_PATH_PLANAR;
	}
	if (ham)
	{
		p->flags |= A314PIC_P_HAM;
		p->path = A314PIC_PATH_PLANAR;
		/* The Pi must see a target without chunky or RGB paths. */
		p->flags &= ~A314PIC_P_V43;
	}
	return locked;
}
