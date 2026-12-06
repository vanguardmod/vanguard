/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * bg_vg_i18n.c — encoder (qagame) and decoder (cgame) of translatable
 * server texts. Design, wire format and rules: bg_vg_i18n.h and
 * docs/I18N.md. Only libc, so tests/i18n/ builds it standalone.
 */

#include <stdio.h>    /* snprintf, vsnprintf */
#include <string.h>

#include "bg_vg_i18n.h"

/* ------------------------------------------------------------------ */
/* Conversion parsing (shared by IsSentence, Msgid and Encode)        */
/* ------------------------------------------------------------------ */

/*
 * One parsed printf conversion. Width/precision given as '*' are
 * flagged so the encoder fetches them from the argument list first,
 * exactly like printf does.
 */
typedef struct
{
	char flags[8];  /* "-+ #0" characters as written                 */
	int  width;     /* -1 = none                                     */
	int  widthStar; /* 1 = width is an int argument                  */
	int  prec;      /* -1 = none                                     */
	int  precStar;  /* 1 = precision is an int argument              */
	char lmod;      /* 'h', 'l' or 0                                 */
	char conv;      /* conversion character                          */
} vg_tr_spec_t;

/*
 * vg_TrParseSpec — parse the conversion that starts right AFTER a '%'.
 * Returns the number of characters consumed (> 0), or 0 if the text is
 * not a supported conversion. "%%" is not handled here (callers check
 * for it first) because it consumes no argument.
 */
static int vg_TrParseSpec(const char *p, vg_tr_spec_t *s)
{
	const char *start = p;
	int        nf     = 0;

	memset(s, 0, sizeof(*s));
	s->width = -1;
	s->prec  = -1;

	while (*p && strchr("-+ #0", *p))
	{
		if (nf < (int)sizeof(s->flags) - 1)
		{
			s->flags[nf++] = *p;
		}
		p++;
	}
	if (*p == '*')
	{
		s->widthStar = 1;
		p++;
	}
	else if (*p >= '0' && *p <= '9')
	{
		s->width = 0;
		while (*p >= '0' && *p <= '9')
		{
			/* Cap keeps a silly width from overflowing int; real
			 * formats use two digits at most. */
			if (s->width < 1000)
			{
				s->width = s->width * 10 + (*p - '0');
			}
			p++;
		}
	}
	if (*p == '.')
	{
		p++;
		if (*p == '*')
		{
			s->precStar = 1;
			p++;
		}
		else
		{
			s->prec = 0;
			while (*p >= '0' && *p <= '9')
			{
				if (s->prec < 1000)
				{
					s->prec = s->prec * 10 + (*p - '0');
				}
				p++;
			}
		}
	}
	if (*p == 'h' || *p == 'l')
	{
		s->lmod = *p++;
	}
	if (!*p || !strchr("diuoxXcseEfFgGp", *p))
	{
		return 0;
	}
	s->conv = *p++;
	return (int)(p - start);
}

/* ------------------------------------------------------------------ */
/* Bounded writer                                                      */
/* ------------------------------------------------------------------ */

/*
 * All output goes through this writer: it never writes past size - 1
 * and keeps `reserve` bytes free for a closing RS, so even a cut
 * segment stays well-formed.
 */
typedef struct
{
	char   *buf;
	size_t size;
	size_t len;
	size_t reserve;
} vg_tr_out_t;

static void vg_TrOutInit(vg_tr_out_t *o, char *buf, size_t size)
{
	o->buf     = buf;
	o->size    = size;
	o->len     = 0;
	o->reserve = 0;
	if (size)
	{
		buf[0] = '\0';
	}
}

static void vg_TrPutc(vg_tr_out_t *o, char c)
{
	if (o->size && o->len + 1 + o->reserve < o->size)
	{
		o->buf[o->len++] = c;
		o->buf[o->len]   = '\0';
	}
}

static void vg_TrPutn(vg_tr_out_t *o, const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n && s[i]; i++)
	{
		vg_TrPutc(o, s[i]);
	}
}

/* ------------------------------------------------------------------ */
/* Public: classification and msgid                                   */
/* ------------------------------------------------------------------ */

int vg_TrIsSentence(const char *fmt)
{
	const char   *p;
	vg_tr_spec_t s;
	int          n;

	if (!fmt)
	{
		return 0;
	}
	for (p = fmt; *p; )
	{
		if (*p == '%')
		{
			if (p[1] == '%')
			{
				p += 2;
				continue;
			}
			n = vg_TrParseSpec(p + 1, &s);
			p += 1 + n;  /* n == 0: skip the lone '%' only */
			continue;
		}
		/* Colour code: '^' plus any character except '^' and NUL, the
		 * same rule as Q_IsColorString. The colour letter is not text. */
		if (*p == '^' && p[1] && p[1] != '^')
		{
			p += 2;
			continue;
		}
		if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))
		{
			return 1;
		}
		p++;
	}
	return 0;
}

int vg_TrMsgid(const char *fmt, char *out, size_t size)
{
	vg_tr_out_t  o;
	vg_tr_spec_t s;
	const char   *p;
	int          count = 0;
	int          n;

	vg_TrOutInit(&o, out, size);
	if (!fmt)
	{
		return 0;
	}
	for (p = fmt; *p; )
	{
		if (*p == '%' && p[1] == '%')
		{
			/* not "{%}": a percent sign would turn into '.' on the wire */
			vg_TrPutn(&o, "{pct}", 5);
			p += 2;
			continue;
		}
		if (*p == '%')
		{
			n = vg_TrParseSpec(p + 1, &s);
			if (!n || count >= VG_TR_MAX_ARGS)
			{
				/* Unsupported or too many conversions: not a msgid. */
				vg_TrOutInit(&o, out, size);
				vg_TrPutn(&o, fmt, strlen(fmt));
				return -1;
			}
			count++;
			vg_TrPutc(&o, '{');
			vg_TrPutc(&o, (char)('0' + count));
			vg_TrPutc(&o, '}');
			p += 1 + n;
			continue;
		}
		vg_TrPutc(&o, *p++);
	}
	return count;
}

/* ------------------------------------------------------------------ */
/* Public: encoder                                                     */
/* ------------------------------------------------------------------ */

/*
 * vg_TrBuildSpec — printf spec text for one conversion with the '*'
 * values already resolved, e.g. "%-8s" or "%.2f".
 */
static void vg_TrBuildSpec(const vg_tr_spec_t *s, int width, int prec, char *spec, size_t size)
{
	char w[16];
	char pr[16];
	char lm[2];

	w[0]  = '\0';
	pr[0] = '\0';
	if (width >= 0 || s->widthStar)
	{
		snprintf(w, sizeof(w), "%d", width);
	}
	if (prec >= 0)
	{
		snprintf(pr, sizeof(pr), ".%d", prec);
	}
	lm[0] = s->lmod;
	lm[1] = '\0';
	snprintf(spec, size, "%%%s%s%s%s%c", s->flags, w, pr, lm, s->conv);
}

int vg_TrEncodeV(char *out, size_t size, const char *fmt, va_list ap)
{
	char         msgid[VG_TR_TEXT_MAX];
	char         arg[VG_TR_TEXT_MAX];
	char         spec[48];
	vg_tr_out_t  o;
	vg_tr_spec_t s;
	const char   *p;
	int          n;
	int          width;
	int          prec;

	if (!size)
	{
		return 0;
	}
	if (!fmt)
	{
		out[0] = '\0';
		return 0;
	}

	/* Not a sentence, or a format the msgid rule cannot express:
	 * plain text, exactly what the call site printed before i18n. */
	if (!vg_TrIsSentence(fmt) || vg_TrMsgid(fmt, msgid, sizeof(msgid)) < 0)
	{
		vsnprintf(out, size, fmt, ap);
		out[size - 1] = '\0';
		return (int)strlen(out);
	}

	vg_TrOutInit(&o, out, size);
	vg_TrPutc(&o, VG_TR_GS);
	o.reserve = 1;  /* room for the closing RS, whatever gets cut */
	vg_TrPutn(&o, msgid, strlen(msgid));

	for (p = fmt; *p; )
	{
		if (*p != '%')
		{
			p++;
			continue;
		}
		if (p[1] == '%')
		{
			p += 2;
			continue;
		}
		n = vg_TrParseSpec(p + 1, &s);  /* never 0: vg_TrMsgid accepted fmt */
		p += 1 + n;

		/* Fetch '*' values first, in printf order (width, precision). */
		width = s.width;
		prec  = s.prec;
		if (s.widthStar)
		{
			width = va_arg(ap, int);
		}
		if (s.precStar)
		{
			prec = va_arg(ap, int);
			if (prec < 0)
			{
				prec = -1;  /* negative precision = none (C rule) */
			}
		}
		vg_TrBuildSpec(&s, width, prec, spec, sizeof(spec));

		/* va_arg stays in THIS function on purpose: a va_list handed to
		 * a helper is indeterminate for the caller afterwards (C89). */
		switch (s.conv)
		{
		case 'd':
		case 'i':
		case 'c':
			if (s.lmod == 'l')
			{
				snprintf(arg, sizeof(arg), spec, va_arg(ap, long));
			}
			else
			{
				snprintf(arg, sizeof(arg), spec, va_arg(ap, int));
			}
			break;
		case 'u':
		case 'o':
		case 'x':
		case 'X':
			if (s.lmod == 'l')
			{
				snprintf(arg, sizeof(arg), spec, va_arg(ap, unsigned long));
			}
			else
			{
				snprintf(arg, sizeof(arg), spec, va_arg(ap, unsigned int));
			}
			break;
		case 's':
		{
			const char *str = va_arg(ap, const char *);

			snprintf(arg, sizeof(arg), spec, str ? str : "(null)");
			break;
		}
		case 'p':
			snprintf(arg, sizeof(arg), spec, va_arg(ap, void *));
			break;
		default:  /* e E f F g G */
			snprintf(arg, sizeof(arg), spec, va_arg(ap, double));
			break;
		}
		vg_TrPutc(&o, VG_TR_US);
		vg_TrPutn(&o, arg, strlen(arg));
	}

	o.reserve = 0;
	vg_TrPutc(&o, VG_TR_RS);
	return (int)o.len;
}

int vg_TrEncode(char *out, size_t size, const char *fmt, ...)
{
	va_list ap;
	int     n;

	va_start(ap, fmt);
	n = vg_TrEncodeV(out, size, fmt, ap);
	va_end(ap);
	return n;
}

int vg_TrEncodeStr(char *out, size_t size, const char *msgid)
{
	vg_tr_out_t o;

	vg_TrOutInit(&o, out, size);
	if (!msgid || !msgid[0])
	{
		return 0;
	}
	vg_TrPutc(&o, VG_TR_GS);
	o.reserve = 1;
	vg_TrPutn(&o, msgid, strlen(msgid));
	o.reserve = 0;
	vg_TrPutc(&o, VG_TR_RS);
	return (int)o.len;
}

/* ------------------------------------------------------------------ */
/* Public: decoder                                                     */
/* ------------------------------------------------------------------ */

static void vg_TrDecodeSlice(const char *in, size_t len, vg_tr_out_t *o,
                             vg_tr_translate_fn translate, int depth);

/*
 * vg_TrSegmentEnd — index of the RS that closes the segment whose
 * content starts at in[0], honouring nested segments; len if the
 * segment is cut (no closing RS): the rest counts as the segment.
 */
static size_t vg_TrSegmentEnd(const char *in, size_t len)
{
	size_t i;
	int    level = 0;

	for (i = 0; i < len; i++)
	{
		if (in[i] == VG_TR_GS)
		{
			level++;
		}
		else if (in[i] == VG_TR_RS)
		{
			if (!level)
			{
				return i;
			}
			level--;
		}
	}
	return len;
}

/*
 * v0.16.0: language of the bilingual segments (VG_TR_LANG_MSGID). Only
 * the first two letters matter ("de", "de_DE"). File-static like the
 * rotating buffers below: cgame and qagame are separate modules, so
 * each has its own copy; qagame never sets it and renders English.
 */
static char vg_tr_lang[8] = "en";

void vg_TrSetLanguage(const char *lang)
{
	size_t i;

	for (i = 0; lang && lang[i] && i < sizeof(vg_tr_lang) - 1; i++)
	{
		char c = lang[i];

		vg_tr_lang[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
	}
	vg_tr_lang[i] = '\0';
}

int vg_TrEncodeLang(char *out, size_t size, const char *en, const char *de)
{
	vg_tr_out_t o;

	vg_TrOutInit(&o, out, size);
	if (!de || !de[0])
	{
		/* No German text: plain English, no segment at all, so the
		 * line looks exactly like any other server text. */
		vg_TrPutn(&o, en ? en : "", strlen(en ? en : ""));
		return (int)strlen(out);
	}
	vg_TrPutc(&o, VG_TR_GS);
	vg_TrPutn(&o, VG_TR_LANG_MSGID, strlen(VG_TR_LANG_MSGID));
	vg_TrPutc(&o, VG_TR_US);
	vg_TrPutn(&o, en ? en : "", strlen(en ? en : ""));
	vg_TrPutc(&o, VG_TR_US);
	vg_TrPutn(&o, de, strlen(de));
	vg_TrPutc(&o, VG_TR_RS);
	return (int)strlen(out);
}

/*
 * vg_TrRenderSegment — seg/len is the content between GS and RS:
 * msgid, then US-separated arguments (nested segments inside an
 * argument are skipped over when splitting).
 */
static void vg_TrRenderSegment(const char *seg, size_t len, vg_tr_out_t *o,
                               vg_tr_translate_fn translate, int depth)
{
	const char *partStart[VG_TR_MAX_ARGS + 1];
	size_t     partLen[VG_TR_MAX_ARGS + 1];
	char       msgid[VG_TR_TEXT_MAX];
	char       text[VG_TR_TEXT_MAX];
	const char *tr;
	int        parts = 1;
	int        level = 0;
	size_t     i;
	size_t     from  = 0;
	size_t     n;

	/* Split at top-level US. Arguments past the ninth are ignored. */
	partStart[0] = seg;
	for (i = 0; i < len; i++)
	{
		if (seg[i] == VG_TR_GS)
		{
			level++;
		}
		else if (seg[i] == VG_TR_RS && level)
		{
			level--;
		}
		else if (seg[i] == VG_TR_US && !level)
		{
			partLen[parts - 1] = i - from;
			if (parts > VG_TR_MAX_ARGS)
			{
				break;
			}
			from              = i + 1;
			partStart[parts++] = seg + from;
		}
	}
	/* The last part ends at the segment end. When the loop stopped at
	 * a tenth argument instead, the ninth's length is already set. */
	if (i >= len)
	{
		partLen[parts - 1] = len - from;
	}

	n = partLen[0] < sizeof(msgid) - 1 ? partLen[0] : sizeof(msgid) - 1;
	memcpy(msgid, partStart[0], n);
	msgid[n] = '\0';

	/* v0.16.0 bilingual free text (vg_TrEncodeLang): the reserved
	 * msgid VG_TR_LANG_MSGID carries an English and a German text that
	 * an admin wrote (server banners). There is nothing to look up in a
	 * catalogue; the decoder picks the variant for the language set
	 * with vg_TrSetLanguage (cgame: cl_lang), English when there is no
	 * German text or the player's language is not German. */
	if (!strcmp(msgid, VG_TR_LANG_MSGID))
	{
		int pick = 1;

		if (parts > 2 && partLen[2] > 0 && vg_tr_lang[0] == 'd' && vg_tr_lang[1] == 'e')
		{
			pick = 2;
		}
		if (pick < parts)
		{
			vg_TrDecodeSlice(partStart[pick], partLen[pick], o, translate, depth + 1);
		}
		return;
	}

	tr = translate ? translate(msgid) : NULL;
	if (!tr || !tr[0])
	{
		tr = msgid;
	}
	/* Copy: CG_TranslateString hands out rotating buffers, which the
	 * nested argument translations below could overwrite. */
	strncpy(text, tr, sizeof(text) - 1);
	text[sizeof(text) - 1] = '\0';

	for (i = 0; text[i]; )
	{
		if (text[i] == '{' && text[i + 1] >= '1' && text[i + 1] <= '9' && text[i + 2] == '}')
		{
			int a = text[i + 1] - '0';

			if (a < parts)
			{
				vg_TrDecodeSlice(partStart[a], partLen[a], o, translate, depth + 1);
			}
			else
			{
				/* Missing argument (bad translation or cut segment):
				 * show the placeholder, never garbage. */
				vg_TrPutn(o, text + i, 3);
			}
			i += 3;
			continue;
		}
		if (!strncmp(text + i, "{pct}", 5))
		{
			vg_TrPutc(o, '%');
			i += 5;
			continue;
		}
		if (text[i] != VG_TR_GS && text[i] != VG_TR_RS && text[i] != VG_TR_US)
		{
			vg_TrPutc(o, text[i]);
		}
		i++;
	}
}

static void vg_TrDecodeSlice(const char *in, size_t len, vg_tr_out_t *o,
                             vg_tr_translate_fn translate, int depth)
{
	size_t i;
	size_t end;

	for (i = 0; i < len && in[i]; )
	{
		if (in[i] == VG_TR_GS)
		{
			end = i + 1 + vg_TrSegmentEnd(in + i + 1, len - i - 1);
			if (depth < VG_TR_MAX_DEPTH)
			{
				vg_TrRenderSegment(in + i + 1, end - i - 1, o, translate, depth);
			}
			else
			{
				/* Too deep: plain copy without framing bytes. */
				size_t k;

				for (k = i + 1; k < end; k++)
				{
					if (in[k] != VG_TR_GS && in[k] != VG_TR_RS && in[k] != VG_TR_US)
					{
						vg_TrPutc(o, in[k]);
					}
				}
			}
			i = end + 1;
			continue;
		}
		if (in[i] != VG_TR_RS && in[i] != VG_TR_US)
		{
			vg_TrPutc(o, in[i]);
		}
		i++;
	}
}

int vg_TrDecode(const char *in, char *out, size_t size, vg_tr_translate_fn translate)
{
	vg_tr_out_t o;

	vg_TrOutInit(&o, out, size);
	if (!in)
	{
		return 0;
	}
	vg_TrDecodeSlice(in, strlen(in), &o, translate, 0);
	return (int)o.len;
}

int vg_TrHasSegment(const char *text)
{
	return text && strchr(text, VG_TR_GS) != NULL;
}

/* ------------------------------------------------------------------ */
/* Public: va()-style helpers                                          */
/* ------------------------------------------------------------------ */

/*
 * vg_TrNextBuf — one of 8 rotating buffers, like va(). Function-static
 * state on purpose (the SDK's va() does the same): the helpers must be
 * usable inside a single va("print ...") expression.
 */
static char *vg_TrNextBuf(void)
{
	static char bufs[8][VG_TR_TEXT_MAX];
	static int  idx = 0;

	idx = (idx + 1) & 7;
	return bufs[idx];
}

const char *vg_Tr(const char *fmt, ...)
{
	va_list ap;
	char    *buf = vg_TrNextBuf();

	va_start(ap, fmt);
	vg_TrEncodeV(buf, VG_TR_TEXT_MAX, fmt, ap);
	va_end(ap);
	return buf;
}

const char *vg_TrStr(const char *msgid)
{
	char *buf = vg_TrNextBuf();

	vg_TrEncodeStr(buf, VG_TR_TEXT_MAX, msgid);
	return buf;
}

const char *vg_TrEnglish(const char *text)
{
	char *buf = vg_TrNextBuf();

	vg_TrDecode(text, buf, VG_TR_TEXT_MAX, NULL);
	return buf;
}
