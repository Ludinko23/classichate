#include "Drawer2D.h"
#include "String_.h"
#include "Graphics.h"
#include "Funcs.h"
#include "Platform.h"
#include "ExtMath.h"
#include "Logger.h"
#include "Game.h"
#include "Event.h"
#include "Chat.h"
#include "Stream.h"
#include "Utils.h"
#include "Errors.h"
#include "Window.h"
#include "Options.h"
#include "TexturePack.h"
#include "SystemFonts.h"

struct _Drawer2DData Drawer2D;
#define Font_IsBitmap(font) (!(font)->handle)

void DrawTextArgs_Make(struct DrawTextArgs* args, STRING_REF const cc_string* text, struct FontDesc* font, cc_bool useShadow) {
	args->text = *text;
	args->font = font;
	args->useShadow = useShadow;
}

void DrawTextArgs_MakeEmpty(struct DrawTextArgs* args, struct FontDesc* font, cc_bool useShadow) {
	args->text = String_Empty;
	args->font = font;
	args->useShadow = useShadow;
}


/*########################################################################################################################*
*-----------------------------------------------------Font functions------------------------------------------------------*
*#########################################################################################################################*/
int Drawer2D_AdjHeight(int point) { return Math_CeilDiv(point * 3, 2); }

void Font_MakeBitmapped(struct FontDesc* desc, int size, int flags) {
	/* TODO: Scale X and Y independently */
	size = Display_ScaleY(size);
	desc->handle = NULL;
	desc->size   = size;
	desc->flags  = flags;
	desc->height = Drawer2D_AdjHeight(size);
}

void Font_Make(struct FontDesc* desc, int size, int flags) {
	if (Drawer2D.BitmappedText) {
		Font_MakeBitmapped(desc, size, flags);
	} else {
		SysFont_MakeDefault(desc, size, flags);
	}
}

void Font_Free(struct FontDesc* desc) {
	desc->size = 0;
	if (Font_IsBitmap(desc)) return;

	SysFont_Free(desc);
	desc->handle = NULL;
}

static struct Bitmap fontBitmap;
static int tileSize = 8; /* avoid divide by 0 if default.png missing */
/* So really 16 characters per row */
#define LOG2_CHARS_PER_ROW 4

static int tileWidths[256];

#define UNICODE_FONT_PAGES 128
struct UnicodeFontPage {
	cc_uint32 base;
	struct Bitmap bmp;
	int widths[256];
};
static struct UnicodeFontPage unicodePages[UNICODE_FONT_PAGES];
static cc_bool unicodeFontAtlasReady;
/* Glyph page number (codepoint >> 8) -> index into unicodePages + 1, or 0 if not loaded. */
/* Text drawing looks pages up once per character, so this avoids scanning every slot each time */
static cc_uint8 unicodePageIndex[0x1100];

static void UnicodePage_Free(struct UnicodeFontPage* page) {
	if (page->bmp.scan0) {
		cc_uint32 num = page->base >> 8;
		if (num < Array_Elems(unicodePageIndex) && unicodePageIndex[num] == (page - unicodePages) + 1)
			unicodePageIndex[num] = 0;
		Mem_Free(page->bmp.scan0);
	}
	Mem_Set(page, 0, sizeof(*page));
}

static void UnicodePages_Reset(void* obj) {
	int i;
	for (i = 0; i < UNICODE_FONT_PAGES; i++) UnicodePage_Free(&unicodePages[i]);
	unicodeFontAtlasReady = false;
}

static struct UnicodeFontPage* UnicodePage_Find(cc_uint32 base) {
	cc_uint32 num = base >> 8;
	int idx;
	if (num >= Array_Elems(unicodePageIndex)) return NULL;

	idx = unicodePageIndex[num];
	return idx ? &unicodePages[idx - 1] : NULL;
}

static void UnicodePage_CalculateWidths(struct UnicodeFontPage* page) {
	int i, x, y, xx;
	BitmapCol* row;
	Mem_Set(page->widths, 0, sizeof(page->widths));
	for (y = 0; y < page->bmp.height; y++) {
		row = Bitmap_GetRow(&page->bmp, y);
		for (x = 0; x < page->bmp.width; x += tileSize) {
			i = (y / tileSize) * 16 + (x / tileSize);
			for (xx = tileSize - 1; xx >= 0; xx--) {
				if (!BitmapCol_A(row[x + xx])) continue;
				page->widths[i] = max(page->widths[i], xx + 1);
				break;
			}
		}
	}
	page->widths[' '] = tileSize / 4;
}

/* PNG filename format: unicode-XXXX.png, where XXXX is the Unicode page
   number (codepoint >> 8), and each image is a 16x16 grid of glyphs. */
static cc_bool UnicodePage_ParseName(const cc_string* name, cc_uint32* page) {
	static const cc_string prefix = String_FromConst("unicode-");
	cc_uint32 base = 0;
	int i, digit;

	if (name->length != 16 || !String_CaselessStarts(name, &prefix)) return false;
	if (name->buffer[12] != '.' || name->buffer[13] != 'p'
		|| name->buffer[14] != 'n' || name->buffer[15] != 'g') return false;
	for (i = 8; i < 12; i++) {
		char c = name->buffer[i];
		if (c >= '0' && c <= '9') digit = c - '0';
		else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
		else return false;
		base = (base << 4) | digit;
	}
	if (base > 0x10FF) return false;
	*page = base << 8;
	return true;
}

cc_bool Drawer2D_IsUnicodePageName(const cc_string* name) {
	cc_uint32 base;
	return UnicodePage_ParseName(name, &base);
}

static void UnicodePage_Load(struct Stream* stream, const cc_string* name, cc_bool replace) {
	struct Bitmap bmp;
	struct UnicodeFontPage* page = NULL;
	cc_uint32 base = 0;
	int i;
	cc_result res;

	if (!UnicodePage_ParseName(name, &base)) return;
	if (!replace && UnicodePage_Find(base)) return; /* earlier (higher priority) pack already provided it */

	res = Png_Decode(&bmp, stream);
	if (res) { Logger_SysWarn2(res, "decoding", name); Mem_Free(bmp.scan0); return; }
	if (bmp.width != bmp.height || bmp.width < 16 || !Math_IsPowOf2(bmp.width)
		|| (unicodeFontAtlasReady && (bmp.width != fontBitmap.width || bmp.height != fontBitmap.height))) {
		Mem_Free(bmp.scan0);
		return;
	}
	page = UnicodePage_Find(base);
	if (!page) {
		for (i = 0; i < UNICODE_FONT_PAGES; i++) {
			if (!unicodePages[i].bmp.scan0) { page = &unicodePages[i]; break; }
		}
	}
	if (!page) {
		Mem_Free(bmp.scan0);
		return; /* Keep existing page pointers stable while text is being drawn. */
	}
	if (page->bmp.scan0) UnicodePage_Free(page);
	page->base = base;
	page->bmp = bmp;
	unicodePageIndex[base >> 8] = (cc_uint8)((page - unicodePages) + 1);
	if (unicodeFontAtlasReady) UnicodePage_CalculateWidths(page);
	Event_RaiseVoid(&ChatEvents.FontChanged);
}

/* In-game: raised for every file of a (newly selected) texture pack */
static void UnicodePage_Process(void* obj, struct Stream* stream, const cc_string* name) {
	UnicodePage_Load(stream, name, true);
}

/* Launcher: loads a page from the texture pack, unless one was already loaded */
void Drawer2D_LoadUnicodePage(struct Stream* stream, const cc_string* name) {
	UnicodePage_Load(stream, name, false);
}

static struct UnicodeFontPage* UnicodePage_ForCodepoint(cc_codepoint cp) {
	return UnicodePage_Find(cp & ~0xFFu);
}

static int UnicodeGlyph_Width(int point, const int* widths, int glyph) {
	return Math_CeilDiv(widths[glyph] * point, tileSize);
}


/* Finds the right-most non-transparent pixel in each tile in default.png */
static void CalculateTextWidths(void) {
	int width = fontBitmap.width, height = fontBitmap.height;
	BitmapCol* row;
	int i, x, y, xx, tileY;

	for (y = 0; y < height; y++) {
		tileY = y / tileSize;
		row   = Bitmap_GetRow(&fontBitmap, y);
		i     = 0 | (tileY << LOG2_CHARS_PER_ROW);

		/* Iterate through each tile on current scanline */
		for (x = 0; x < width; x += tileSize, i++) {
			/* Iterate through each pixel of the given character, on the current scanline */
			for (xx = tileSize - 1; xx >= 0; xx--) {
				if (!BitmapCol_A(row[x + xx])) continue;

				/* Check if this is the pixel furthest to the right, for the current character */
				tileWidths[i] = max(tileWidths[i], xx + 1);
				break;
			}
		}
	}
	tileWidths[' '] = tileSize / 4;
}

static void FreeFontBitmap(void) {
	int i;
	for (i = 0; i < Array_Elems(tileWidths); i++) tileWidths[i] = 0;
	Mem_Free(fontBitmap.scan0);
}

cc_bool Font_SetBitmapAtlas(struct Bitmap* bmp) {
	/* If not all of these cases are accounted for, end up overwriting memory after tileWidths */
	if (bmp->width != bmp->height) {
		static const cc_string msg = String_FromConst("&cWidth of default.png must equal its height");
		Logger_WarnFunc(&msg);
		return false;
	} else if (bmp->width < 16) {
		static const cc_string msg = String_FromConst("&cdefault.png must be at least 16 pixels wide");
		Logger_WarnFunc(&msg);
		return false;
	} else if (!Math_IsPowOf2(bmp->width)) {
		static const cc_string msg = String_FromConst("&cWidth of default.png must be a power of two");
		Logger_WarnFunc(&msg);
		return false;
	}

	/* TODO: Use shift instead of mul/div */
	FreeFontBitmap();
	fontBitmap = *bmp;
	tileSize   = bmp->width >> LOG2_CHARS_PER_ROW;

	CalculateTextWidths();
	unicodeFontAtlasReady = true;
	{
		int i;
		for (i = 0; i < UNICODE_FONT_PAGES; i++) {
			if (!unicodePages[i].bmp.scan0) continue;
			if (unicodePages[i].bmp.width != bmp->width || unicodePages[i].bmp.height != bmp->height) {
				UnicodePage_Free(&unicodePages[i]);
			} else {
				UnicodePage_CalculateWidths(&unicodePages[i]);
			}
		}
	}
	return true;
}

void Font_SetPadding(struct FontDesc* desc, int amount) {
	if (!Font_IsBitmap(desc)) return;
	desc->height = desc->size + Display_ScaleY(amount) * 2;
}


/*########################################################################################################################*
*---------------------------------------------------Drawing functions-----------------------------------------------------*
*#########################################################################################################################*/
cc_bool Drawer2D_Clamp(struct Context2D* ctx, int* x, int* y, int* width, int* height) {
	if (*x >= ctx->width || *y >= ctx->height) return false;

	/* origin is negative, move inside */
	if (*x < 0) { *width  += *x; *x = 0; }
	if (*y < 0) { *height += *y; *y = 0; }

	*width  = min(*x + *width,  ctx->width)  - *x;
	*height = min(*y + *height, ctx->height) - *y;
	return *width > 0 && *height > 0;
}
#define Drawer2D_ClampPixel(p) p = (p < 0 ? 0 : (p > 255 ? 255 : p))

void Context2D_Alloc(struct Context2D* ctx, int width, int height) {
	ctx->width  = width;
	ctx->height = height;
	ctx->meta   = NULL;

	if (Gfx.NonPowTwoTexturesSupport == GFX_NONPOW2_NONE) {
		/* Allocate power-of-2 sized bitmap equal to or greater than the given size */
		width  = Math_NextPowOf2(width);
		height = Math_NextPowOf2(height);
	} else if (Gfx.NonPowTwoTexturesSupport == GFX_NONPOW2_UPLOAD) {
		/* Can upload texture without needing to pad up to power of two */
	}
	
	if (Gfx.MinTexWidth)  { width  = max(width,  Gfx.MinTexWidth);  }
	if (Gfx.MinTexHeight) { height = max(height, Gfx.MinTexHeight); }

	ctx->bmp.width  = width; 
	ctx->bmp.height = height;
	ctx->bmp.scan0  = (BitmapCol*)Mem_AllocCleared(width * height, BITMAPCOLOR_SIZE, "bitmap data");
}

void Context2D_Wrap(struct Context2D* ctx, struct Bitmap* bmp) {
	ctx->bmp    = *bmp;
	ctx->width  = bmp->width;
	ctx->height = bmp->height;
	ctx->meta   = NULL;
}

void Context2D_Free(struct Context2D* ctx) {
	Mem_Free(ctx->bmp.scan0);
}

#define BitmapColor_Raw(r, g, b) (BitmapColor_R_Bits(r) | BitmapColor_G_Bits(g) | BitmapColor_B_Bits(b))
void Gradient_Noise(struct Context2D* ctx, BitmapCol color, int variation,
					int x, int y, int width, int height) {
	struct Bitmap* bmp = (struct Bitmap*)ctx;
	BitmapCol* dst;
	int R, G, B, xx, yy, n;
	int noise, delta;
	cc_uint32 alpha;

	if (!Drawer2D_Clamp(ctx, &x, &y, &width, &height)) return;
	alpha = color & BITMAPCOLOR_A_MASK;

	for (yy = 0; yy < height; yy++) {
		dst = Bitmap_GetRow(bmp, y + yy) + x;

		for (xx = 0; xx < width; xx++, dst++) {
			n = (x + xx) + (y + yy) * 57;
			n = (n << 13) ^ n;

			/*
				float noise = 1.0f - ((n * (n * n * 15731 + 789221) + 1376312589) & 0x7fffffff) / 1073741824.0f;
				int delta = (int)(noise * variation);
			*/
			/* Fixed point equivalent to the above expression */
			noise = ((n * (n * n * 15731 + 789221) + 1376312589) & 0x7fffffff);
			delta = (((1024 - noise / 0x100000)) * variation) >> 10;

			R = BitmapCol_R(color) + delta; Drawer2D_ClampPixel(R);
			G = BitmapCol_G(color) + delta; Drawer2D_ClampPixel(G);
			B = BitmapCol_B(color) + delta; Drawer2D_ClampPixel(B);

			*dst = BitmapColor_Raw(R, G, B) | alpha;
		}
	}
}

void Gradient_Vertical(struct Context2D* ctx, BitmapCol a, BitmapCol b,
					   int x, int y, int width, int height) {
	struct Bitmap* bmp = (struct Bitmap*)ctx;
	BitmapCol* row, color;
	int xx, yy;
	float t;
	if (!Drawer2D_Clamp(ctx, &x, &y, &width, &height)) return;

	for (yy = 0; yy < height; yy++) {
		row = Bitmap_GetRow(bmp, y + yy) + x;
		t   = (float)yy / (height - 1); /* so last row has color of b */

		color = BitmapCol_Make(
			Math_Lerp(BitmapCol_R(a), BitmapCol_R(b), t),
			Math_Lerp(BitmapCol_G(a), BitmapCol_G(b), t),
			Math_Lerp(BitmapCol_B(a), BitmapCol_B(b), t),
			255);

		for (xx = 0; xx < width; xx++) { row[xx] = color; }
	}
}

void Gradient_Blend(struct Context2D* ctx, BitmapCol color, int blend,
					int x, int y, int width, int height) {
	struct Bitmap* bmp = (struct Bitmap*)ctx;
	BitmapCol* dst;
	int R, G, B, xx, yy;
	if (!Drawer2D_Clamp(ctx, &x, &y, &width, &height)) return;

	/* Pre compute the alpha blended source color */
	/* TODO: Avoid shift when multiplying */
	color = BitmapCol_Make(
		BitmapCol_R(color) * blend / 255,
		BitmapCol_G(color) * blend / 255,
		BitmapCol_B(color) * blend / 255,
		0);
	blend = 255 - blend; /* inverse for existing pixels */

	for (yy = 0; yy < height; yy++) {
		dst = Bitmap_GetRow(bmp, y + yy) + x;

		for (xx = 0; xx < width; xx++, dst++) {
			/* TODO: Not shift when multiplying */
			R = BitmapCol_R(color) + (BitmapCol_R(*dst) * blend) / 255;
			G = BitmapCol_G(color) + (BitmapCol_G(*dst) * blend) / 255;
			B = BitmapCol_B(color) + (BitmapCol_B(*dst) * blend) / 255;

			*dst = BitmapColor_RGB(R, G, B);
		}
	}
}

void Context2D_DrawPixels(struct Context2D* ctx, int x, int y, struct Bitmap* src) {
	struct Bitmap* dst = (struct Bitmap*)ctx;
	int width = src->width, height = src->height;
	BitmapCol* dstRow;
	BitmapCol* srcRow;
	int xx, yy;
	if (!Drawer2D_Clamp(ctx, &x, &y, &width, &height)) return;

	for (yy = 0; yy < height; yy++) {
		srcRow = Bitmap_GetRow(src, yy);
		dstRow = Bitmap_GetRow(dst, y + yy) + x;

		for (xx = 0; xx < width; xx++) { dstRow[xx] = srcRow[xx]; }
	}
}

void Context2D_Clear(struct Context2D* ctx, BitmapCol color,
					int x, int y, int width, int height) {
	struct Bitmap* bmp = (struct Bitmap*)ctx;
	BitmapCol* row;
	int xx, yy;
	if (!Drawer2D_Clamp(ctx, &x, &y, &width, &height)) return;

	for (yy = 0; yy < height; yy++) {
		row = Bitmap_GetRow(bmp, y + yy) + x;
		for (xx = 0; xx < width; xx++) { row[xx] = color; }
	}
}


void Drawer2D_MakeTextTexture(struct Texture* tex, struct DrawTextArgs* args) {
	static struct Texture empty = { 0, Tex_Rect(0,0, 0,0), Tex_UV(0,0, 1,1) };
	struct Context2D ctx;
	int width, height;
	/* pointless to draw anything when context is lost */
	if (Gfx.LostContext) { *tex = empty; return; }

	width  = Drawer2D_TextWidth(args);
	if (!width) { *tex = empty; return; }
	height = Drawer2D_TextHeight(args);

	Context2D_Alloc(&ctx, width, height);
	{
		Context2D_DrawText(&ctx, args, 0, 0);
		Context2D_MakeTexture(tex, &ctx);
	}
	Context2D_Free(&ctx);
}

void Context2D_MakeTexture(struct Texture* tex, struct Context2D* ctx) {
	int flags = TEXTURE_FLAG_NONPOW2 | TEXTURE_FLAG_LOWRES;
	int nouv  = Gfx.Limitations & GFX_LIMIT_NO_UV_SUPPORT;
	Gfx_RecreateTexture(&tex->ID, &ctx->bmp, flags, false);
	
	/* TODO need to find a better solution in NoUVSupport case */
	tex->width  = nouv ? ctx->bmp.width  : ctx->width;
	tex->height = nouv ? ctx->bmp.height : ctx->height;
	
	tex->uv.u1  = 0.0f; 
	tex->uv.v1  = 0.0f;
	tex->uv.u2  = Context2D_CalcUV(ctx->width,  ctx->bmp.width);
	tex->uv.v2  = Context2D_CalcUV(ctx->height, ctx->bmp.height);
}

float Context2D_CalcUV(int pixels, int axisLen) {
	if (Gfx.NonPowTwoTexturesSupport == GFX_NONPOW2_UPLOAD) {
		return (float)pixels / (float)Math_NextPowOf2(axisLen);
	} else {
		return (float)pixels / (float)axisLen;
	}
}

cc_bool Drawer2D_ValidColorCodeAt(const cc_string* text, int i) {
	if (i >= text->length) return false;
	return BitmapCol_A(Drawer2D_GetColor(text->buffer[i])) != 0;
}

cc_bool Drawer2D_UNSAFE_NextPart(cc_string* left, cc_string* part, char* colorCode) {
	BitmapCol color;
	char cur;
	int i;

	/* check if current part starts with a colour code */
	if (left->length >= 2 && left->buffer[0] == '&') {
		cur   = left->buffer[1];
		color = Drawer2D_GetColor(cur);
		
		if (BitmapCol_A(color)) {
			*colorCode = cur;
			left->buffer += 2;
			left->length -= 2;
		}
	}

	for (i = 0; i < left->length; i++) 
	{
		if (left->buffer[i] == '&' && Drawer2D_ValidColorCodeAt(left, i + 1)) break;
	}

	/* advance string starts and lengths */
	part->buffer  = left->buffer;
	part->length  = i;
	left->buffer += i;
	left->length -= i;

	return part->length > 0 || left->length > 0;
}

cc_bool Drawer2D_IsEmptyText(const cc_string* text) {
	cc_string left = *text, part;
	char colorCode;

	while (Drawer2D_UNSAFE_NextPart(&left, &part, &colorCode))
	{
		if (part.length) return false;
	}
	return true;
}

void Drawer2D_WithoutColors(cc_string* str, const cc_string* src) {
	cc_string left = *src, part;
	char colorCode;

	while (Drawer2D_UNSAFE_NextPart(&left, &part, &colorCode))
	{
		String_AppendString(str, &part);
	}
}

char Drawer2D_LastColor(const cc_string* text, int start) {
	int i;
	if (start >= text->length) start = text->length - 1;
	
	for (i = start; i >= 0; i--) {
		if (text->buffer[i] != '&') continue;
		if (Drawer2D_ValidColorCodeAt(text, i + 1)) {
			return text->buffer[i + 1];
		}
	}
	return '\0';
}
cc_bool Drawer2D_IsWhiteColor(char c) { return c == '\0' || c == 'f' || c == 'F'; }

/* TODO: Needs to account for DPI */
#define Drawer2D_ShadowOffset(point) (point / 8)
#define Drawer2D_XPadding(point) (Math_CeilDiv(point, 8))
static int Drawer2D_Width(int point, char c) {
	return Math_CeilDiv(tileWidths[(cc_uint8)c] * point, tileSize);
}

void Drawer2D_ReducePadding_Tex(struct Texture* tex, int point, int scale) {
	int padding;
	float vAdj;
	if (!Drawer2D.BitmappedText) return;

	padding = (tex->height - point) / scale;
	vAdj    = (float)padding / Math_NextPowOf2(tex->height);
	tex->uv.v1 += vAdj; tex->uv.v2 -= vAdj;
	tex->height -= (cc_uint16)(padding * 2);
}

void Drawer2D_ReducePadding_Height(int* height, int point, int scale) {
	int padding;
	if (!Drawer2D.BitmappedText) return;

	padding = (*height - point) / scale;
	*height -= padding * 2;
}

void Drawer2D_Fill(struct Bitmap* bmp, int x, int y, int width, int height, BitmapCol color) {
	BitmapCol* row;
	int xx, yy;

	for (yy = y; yy < y + height; yy++) {
		if (yy >= bmp->height) return;
		row = Bitmap_GetRow(bmp, yy);

		for (xx = x; xx < x + width; xx++) {
			if (xx >= bmp->width) break;
			row[xx] = color;
		}
	}
}

static void DrawBitmappedTextCore(struct Bitmap* bmp, struct DrawTextArgs* args, int x, int y, cc_bool shadow) {
	BitmapCol color;
	cc_string text = args->text;
	int i, point = args->font->size, count = 0;
	int xPadding, srcX, srcY, dstX, dstY, fontX, fontY;
	int srcWidth, dstWidth, dstHeight, begX, xx, yy;
	int cellY, underlineY, underlineHeight, charLen;
	cc_codepoint cp;
	BitmapCol* srcRow;
	BitmapCol* dstRow;
	BitmapCol src;
	cc_uint8 coords[DRAWER2D_MAX_TEXT_LENGTH];
	BitmapCol colors[DRAWER2D_MAX_TEXT_LENGTH];
	cc_uint16 dstWidths[DRAWER2D_MAX_TEXT_LENGTH];
	const struct Bitmap* glyphBmps[DRAWER2D_MAX_TEXT_LENGTH];
	const int* glyphWidths[DRAWER2D_MAX_TEXT_LENGTH];

	color = Drawer2D.Colors['f'];
	if (shadow) color = GetShadowColor(color);

	for (i = 0; i < text.length; ) {
		char c = text.buffer[i];
		if (c == '&' && Drawer2D_ValidColorCodeAt(&text, i + 1)) {
			color = Drawer2D_GetColor(text.buffer[i + 1]);
			if (shadow) color = GetShadowColor(color);
			i += 2; continue;
		}
		cp = String_GetCodepoint(&text, i, &charLen);
		if (!charLen) break;
		glyphBmps[count] = &fontBitmap;
		glyphWidths[count] = tileWidths;
		if (charLen == 1) {
			coords[count] = (cc_uint8)c;
			dstWidths[count] = Drawer2D_Width(point, c);
		} else {
			struct UnicodeFontPage* page = UnicodePage_ForCodepoint(cp);
			int glyph = (int)(cp & 0xFF);
			char cp437;
			if (page) {
				glyphBmps[count] = &page->bmp;
				glyphWidths[count] = page->widths;
			} else if (Convert_TryCodepointToCP437(cp, &cp437)) {
				glyph = (cc_uint8)cp437;
			} else {
				glyph = '?';
			}
			coords[count] = (cc_uint8)glyph;
			dstWidths[count] = UnicodeGlyph_Width(point, glyphWidths[count], glyph);
		}
		colors[count] = color;
		count++;
		i += charLen;
	}

	dstHeight = point; begX = x;
	y += (args->font->height - dstHeight) / 2;
	xPadding = Drawer2D_XPadding(point);

	for (yy = 0; yy < dstHeight; yy++) {
		dstY = y + yy;
		if ((unsigned)dstY >= (unsigned)bmp->height) continue;
		fontY = yy * tileSize / dstHeight;
		dstRow = Bitmap_GetRow(bmp, dstY);
		for (i = 0; i < count; i++) {
			srcX = (coords[i] & 0x0F) * tileSize;
			srcY = (coords[i] >> 4) * tileSize;
			srcRow = Bitmap_GetRow((struct Bitmap*)glyphBmps[i], fontY + srcY);
			srcWidth = glyphWidths[i][coords[i]];
			dstWidth = dstWidths[i];
			color = colors[i];
			for (xx = 0; xx < dstWidth; xx++) {
				fontX = srcX + xx * srcWidth / max(1, dstWidth);
				src = srcRow[fontX];
				if (!BitmapCol_A(src)) continue;
				dstX = x + xx;
				if ((unsigned)dstX >= (unsigned)bmp->width) continue;
				dstRow[dstX] = BitmapCol_Make(
					BitmapCol_R(src) * BitmapCol_R(color) / 255,
					BitmapCol_G(src) * BitmapCol_G(color) / 255,
					BitmapCol_B(src) * BitmapCol_B(color) / 255,
					BitmapCol_A(src));
			}
			x += dstWidth + xPadding;
		}
		x = begX;
	}
	if (!(args->font->flags & FONT_FLAGS_UNDERLINE)) return;
	cellY = (8 - 1) * dstHeight / 8;
	underlineY = y + cellY;
	underlineHeight = dstHeight - cellY;
	for (i = 0; i < count; ) {
		dstWidth = 0; color = colors[i];
		for (; i < count && color == colors[i]; i++) dstWidth += dstWidths[i] + xPadding;
		Drawer2D_Fill(bmp, x, underlineY, dstWidth, underlineHeight, color);
		x += dstWidth;
	}
}

static void DrawBitmappedText(struct Bitmap* bmp, struct DrawTextArgs* args, int x, int y) {
	int offset = Drawer2D_ShadowOffset(args->font->size);

	if (!fontBitmap.scan0) {
		if (args->useShadow) FallbackFont_DrawText(args, bmp, x, y, true);
		FallbackFont_DrawText(args, bmp, x, y, false);
		return;
	}

	if (args->useShadow) {
		DrawBitmappedTextCore(bmp, args, x + offset, y + offset, true);
	}
	DrawBitmappedTextCore(bmp, args, x, y, false);
}

static int MeasureBitmappedWidth(const struct DrawTextArgs* args) {
	int i, point = args->font->size, xPadding, width = 0, len;
	cc_string text = args->text;
	cc_codepoint cp;
	if (!fontBitmap.scan0) return FallbackFont_TextWidth(args);
	xPadding = Drawer2D_XPadding(point);
	for (i = 0; i < text.length; ) {
		char c = text.buffer[i];
		if (c == '&' && Drawer2D_ValidColorCodeAt(&text, i + 1)) { i += 2; continue; }
		cp = String_GetCodepoint(&text, i, &len);
		if (!len) break;
		if (len == 1) width += Drawer2D_Width(point, c);
		else {
			struct UnicodeFontPage* page = UnicodePage_ForCodepoint(cp);
			char cp437;
			int glyph = page ? (int)(cp & 0xFF) :
				(Convert_TryCodepointToCP437(cp, &cp437) ? (cc_uint8)cp437 : '?');
			width += UnicodeGlyph_Width(point, page ? page->widths : tileWidths, glyph);
		}
		width += xPadding;
		i += len;
	}
	if (!width) return 0;
	if (!(args->font->flags & FONT_FLAGS_PADDING)) width -= xPadding;
	if (args->useShadow) width += Drawer2D_ShadowOffset(point);
	return width;
}

cc_bool Drawer2D_FlipText;

static void DrawTextUpright(struct Bitmap* bmp, struct DrawTextArgs* args, int x, int y) {
	if (Font_IsBitmap(args->font)) { DrawBitmappedText(bmp, args, x, y); return; }

	if (args->useShadow) { SysFont_DrawText(args, bmp, x, y, true); }
	SysFont_DrawText(args, bmp, x, y, false);
}

/* Rotates the given rectangle of pixels by 180 degrees, in place */
static void Rotate180(struct Bitmap* bmp, int x, int y, int width, int height) {
	BitmapCol *top, *bot, tmp;
	int xx, yy, count;

	for (yy = 0; yy < (height + 1) / 2; yy++)
	{
		top = Bitmap_GetRow(bmp, y + yy) + x;
		bot = Bitmap_GetRow(bmp, y + height - 1 - yy) + x;
		count = (top == bot) ? width / 2 : width; /* middle row only needs half swapped */

		for (xx = 0; xx < count; xx++)
		{
			tmp = top[xx]; top[xx] = bot[width - 1 - xx]; bot[width - 1 - xx] = tmp;
		}
	}
}

void Context2D_DrawText(struct Context2D* ctx, struct DrawTextArgs* args, int x, int y) {
	struct Bitmap* bmp = (struct Bitmap*)ctx;
	int w, h, pad, rx, ry, rw, rh;
	if (Drawer2D_IsEmptyText(&args->text)) return;

	if (!Drawer2D_FlipText) { DrawTextUpright(bmp, args, x, y); return; }

	/* Rotate the area the text will go in, draw the text normally, then rotate the area back. */
	/* Text ends up upside down, and the background behind it is restored exactly. */
	w = Drawer2D_TextWidth(args);
	h = Drawer2D_TextHeight(args);

	for (pad = 2; pad >= 0; pad -= 2)
	{
		rx = x - pad; ry = y - pad;
		rw = w + pad * 2; rh = h + pad * 2;
		if (rx < 0 || ry < 0 || rx + rw > ctx->width || ry + rh > ctx->height) continue;

		Rotate180(bmp, rx, ry, rw, rh);
		DrawTextUpright(bmp, args, x, y);
		Rotate180(bmp, rx, ry, rw, rh);
		return;
	}
	DrawTextUpright(bmp, args, x, y); /* partially off-screen, can't flip */
}

int Drawer2D_TextWidth(struct DrawTextArgs* args) {
	if (Font_IsBitmap(args->font)) return MeasureBitmappedWidth(args);
	return SysFont_TextWidth(args);
}

int Drawer2D_TextHeight(struct DrawTextArgs* args) {
	return Font_CalcHeight(args->font, args->useShadow);
}

int Font_CalcHeight(const struct FontDesc* font, cc_bool useShadow) {
	int height = font->height;
	if (Font_IsBitmap(font)) {
		if (useShadow) { height += Drawer2D_ShadowOffset(font->size); }
	} else {
		if (useShadow) height += 2;
	}
	return height;
}

void Drawer2D_DrawClippedText(struct Context2D* ctx, struct DrawTextArgs* args,
								int x, int y, int maxWidth) {
	char strBuffer[512];
	struct DrawTextArgs part;
	int end, start, width, copyLen;

	width = Drawer2D_TextWidth(args);
	if (width <= maxWidth) { Context2D_DrawText(ctx, args, x, y); return; }
	part = *args;
	String_InitArray(part.text, strBuffer);
	copyLen = min(args->text.length, part.text.capacity - 2);
	copyLen = String_SplitPoint(&args->text, copyLen);
	{
		cc_string prefix = String_UNSAFE_Substring(&args->text, 0, copyLen);
		String_AppendString(&part.text, &prefix);
	}

	for (end = part.text.length; end > 0; ) {
		/* Avoid leaving trailing spaces before the ellipsis. */
		while (end > 0 && part.text.buffer[end - 1] == ' ') end--;
		if (!end) break;

		start = end - String_CharLengthBefore(&part.text, end);
		/* Do not leave a dangling colour code. */
		if (start > 0 && part.text.buffer[start - 1] == '&'
			&& Drawer2D_ValidColorCodeAt(&part.text, start)) start--;

		part.text.length = start;
		String_Append(&part.text, '.');
		String_Append(&part.text, '.');
		width = Drawer2D_TextWidth(&part);
		if (width <= maxWidth) { Context2D_DrawText(ctx, &part, x, y); return; }

		if (start <= 2) {
			part.text.length = start;
			width = Drawer2D_TextWidth(&part);
			if (width <= maxWidth) { Context2D_DrawText(ctx, &part, x, y); return; }
		}
		end = start;
	}
}


/*########################################################################################################################*
*---------------------------------------------------Drawer2D component----------------------------------------------------*
*#########################################################################################################################*/
static void DefaultPngProcess(struct Stream* stream, const cc_string* name) {
	struct Bitmap bmp;
	cc_result res;

	if ((res = Png_Decode(&bmp, stream))) {
		Logger_SysWarn2(res, "decoding", name);
		Mem_Free(bmp.scan0);
	} else if (Font_SetBitmapAtlas(&bmp)) {
		Event_RaiseVoid(&ChatEvents.FontChanged);
	} else {
		Mem_Free(bmp.scan0);
	}
}
static struct TextureEntry default_entry = { "default.png", DefaultPngProcess };


/* The default 16 colours are the CGA 16 color palette (without special brown colour) */
/*   See https://en.wikipedia.org/wiki/Color_Graphics_Adapter#With_an_RGBI_monitor for reference */
/* The 16 hex colours below were produced from the following formula: */
/*   R = 191 * ((hex >> 2) & 1) + 64 * (hex >> 3) */
/*   G = 191 * ((hex >> 1) & 1) + 64 * (hex >> 3) */
/*   B = 191 * ((hex >> 0) & 1) + 64 * (hex >> 3) */
static const BitmapCol defaults_0_9[] = {
	BitmapColor_RGB(  0,   0,   0), /* 0 */
	BitmapColor_RGB(  0,   0, 191), /* 1 */
	BitmapColor_RGB(  0, 191,   0), /* 2 */
	BitmapColor_RGB(  0, 191, 191), /* 3 */
	BitmapColor_RGB(191,   0,   0), /* 4 */
	BitmapColor_RGB(191,   0, 191), /* 5 */
	BitmapColor_RGB(191, 191,   0), /* 6 */
	BitmapColor_RGB(191, 191, 191), /* 7 */
	BitmapColor_RGB( 64,  64,  64), /* 8 */
	BitmapColor_RGB( 64,  64, 255)  /* 9 */
};
static const BitmapCol defaults_a_f[] = {
	BitmapColor_RGB( 64, 255,  64), /* A */
	BitmapColor_RGB( 64, 255, 255), /* B */
	BitmapColor_RGB(255,  64,  64), /* C */
	BitmapColor_RGB(255,  64, 255), /* D */
	BitmapColor_RGB(255, 255,  64), /* E */
	BitmapColor_RGB(255, 255, 255), /* F */
};

static void OnReset(void) {
	Mem_Set(Drawer2D.Colors, 0, sizeof(Drawer2D.Colors));

	Mem_Copy(&Drawer2D.Colors['0'], defaults_0_9, sizeof(defaults_0_9));
	Mem_Copy(&Drawer2D.Colors['a'], defaults_a_f, sizeof(defaults_a_f));
	Mem_Copy(&Drawer2D.Colors['A'], defaults_a_f, sizeof(defaults_a_f));
}

static void OnInit(void) {
	OnReset();
	UnicodePages_Reset(NULL);
	Event_Register_(&TextureEvents.FileChanged, NULL, UnicodePage_Process);
	Event_Register_(&TextureEvents.PackChanged, NULL, UnicodePages_Reset);
	TextureEntry_Register(&default_entry);

	Drawer2D.BitmappedText    = Game_ClassicMode || !Options_GetBool(OPT_USE_CHAT_FONT, false);
	Drawer2D.BlackTextShadows = Options_GetBool(OPT_BLACK_TEXT, false);
}

static void OnFree(void) {
	Event_Unregister_(&TextureEvents.FileChanged, NULL, UnicodePage_Process);
	Event_Unregister_(&TextureEvents.PackChanged, NULL, UnicodePages_Reset);
	UnicodePages_Reset(NULL);
	FreeFontBitmap();
	fontBitmap.scan0 = NULL;
}

struct IGameComponent Drawer2D_Component = {
	OnInit,  /* Init  */
	OnFree,  /* Free  */
	OnReset, /* Reset */
};
