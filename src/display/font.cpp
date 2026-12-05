/*
** font.cpp
**
** This file is part of mkxp.
**
** Copyright (C) 2013 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
**
** mkxp is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "font.h"

#include "sharedstate.h"
#include "filesystem.h"
#include "exception.h"
#include "boost-hash.h"
#include "util.h"
#include "config.h"
#include "encoding.h"
#include "vita_diagnostic.h"
#include "core-font-vdmx.h"
#include "core-font-widths.h"

#include "debugwriter.h"

#include <string>
#include <unordered_set>
#include <utility>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdint>
#include <array>
#include <unordered_map>
#include <vector>

#ifdef MKXPZ_BUILD_XCODE
#include "filesystem/filesystem.h"
#endif

#include <SDL_ttf.h>
#include <SDL_endian.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_TABLES_H
#include FT_TRUETYPE_IDS_H

#include <dirent.h>
#include <cstdlib>

#ifdef __vita__
/* src/vita_stubs.cpp: open face 'index' of a font collection (.ttc). */
extern "C" TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index);
#endif

#ifndef MKXPZ_BUILD_XCODE
#ifndef MKXPZ_CJK_FONT
#include "liberation.ttf.xxd"
#include "liberation-serif.ttf.xxd"
#include "liberation-mono.ttf.xxd"
#include "kosugi.ttf.xxd"
#else
#include "wqymicrohei.ttf.xxd"
#endif


#ifndef MKXPZ_CJK_FONT
#define BUNDLED_FONT liberation
#else
#define BUNDLED_FONT wqymicrohei
#endif

#define BUNDLED_FONT_DECL(FONT) \
	extern unsigned char ___assets_##FONT##_ttf[]; \
	extern unsigned int ___assets_##FONT##_ttf_len;

BUNDLED_FONT_DECL(liberation)

#ifndef MKXPZ_CJK_FONT
/* Generic fallback pack: metric-compatible OFL substitutes for the licensed
 * Windows families games commonly request. Registered as always-present
 * font sets at startup; see builtinFallbackFor(). */
extern unsigned char ___assets_liberation_serif_ttf[];
extern unsigned int ___assets_liberation_serif_ttf_len;
extern unsigned char ___assets_liberation_mono_ttf[];
extern unsigned int ___assets_liberation_mono_ttf_len;
/* Kosugi (Apache 2.0, subset): half-width Latin like MS Gothic. */
extern unsigned char ___assets_kosugi_ttf[];
extern unsigned int ___assets_kosugi_ttf_len;
#endif

#define BUNDLED_FONT_D(f) ___assets_## f ##_ttf
#define BUNDLED_FONT_L(f) ___assets_## f ##_ttf_len

// Go fuck yourself CPP
#define BNDL_F_D(f) BUNDLED_FONT_D(f)
#define BNDL_F_L(f) BUNDLED_FONT_L(f)

#endif

/* Dirty hack to get the FT_Face.
 * SDL_ttf will probably never move it from the beginning of the struct. */
#define TTF_FONT_TO_FT_FACE(font) (*reinterpret_cast<FT_Face *>(font))

static SDL_RWops *openBundledFont()
{
#ifndef MKXPZ_BUILD_XCODE
    return SDL_RWFromConstMem(BNDL_F_D(BUNDLED_FONT), BNDL_F_L(BUNDLED_FONT));
#else
    return SDL_RWFromFile(mkxp_fs::getPathForAsset("Fonts/liberation", "ttf").c_str(), "rb");
#endif
}


/* <name, size> */
typedef std::pair<std::string, int> FontSizeKey;
/* <name, ppem> */
typedef std::pair<std::string, int> FontPPEMKey;

/* Pool handles per requested size, not only per ppem: two sizes can round to
 * one ppem yet need different Windows advance widths (vitaTtfUseWindowsAdvances). */
static inline int fontPoolKey(int ppemMult, int size)
{
	return (ppemMult & 0xFFFF) | (size << 16);
}

#ifdef __vita__
void vitaTtfUseWindowsAdvances(TTF_Font *font, double cellHeight);
void vitaTtfUseTableAdvances(TTF_Font *font, const uint8_t *widths,
                             const uint16_t *codepoints, int count);
#endif

struct FontSet
{
	/* 'Regular' style */
	std::string regular;

	/* Any other styles (used in case no 'Regular' exists) */
	std::string other;

	/* 'Regular' style obtained via SFNT */
	std::string sfnt_regular;

	/* Any other styles obtained via SFNT */
	std::string sfnt_other;

	/* Face inside a collection (.ttc) for the path of the same name. */
	long regular_index = 0;
	long other_index = 0;
	long sfnt_regular_index = 0;
	long sfnt_other_index = 0;

	const std::string *operator->() const noexcept
	{
		if (!sfnt_regular.empty())
			return &sfnt_regular;
		if (!sfnt_other.empty())
			return &sfnt_other;
		if (!regular.empty())
			return &regular;
		return &other;
	}

	/* Face index of the file operator-> picks. */
	long faceIndex() const noexcept
	{
		if (!sfnt_regular.empty())
			return sfnt_regular_index;
		if (!sfnt_other.empty())
			return sfnt_other_index;
		if (!regular.empty())
			return regular_index;
		return other_index;
	}
};

struct SharedFontStatePrivate
{
	/* Maps: font family name, To: substituted family name,
	 * as specified via configuration file / arguments */
	BoostHash<std::string, std::string> subs;

	/* Maps: font family name, To: set of physical
	 * font filenames located in "Fonts/" */
	BoostHash<std::string, FontSet> sets;

	/* HardRPG user fonts (see initUserFonts): family -> font file and
	 * face index inside it. Used only for families the game itself does
	 * not provide. */
	struct UserFont
	{
		std::string path;
		long index = 0;
		bool regular = false;
	};
	std::unordered_map<std::string, UserFont> userFonts;

	/* Pool of font size to ppem values */
	BoostHash<FontSizeKey, int> size_to_ppem;

	/* Pool of already opened fonts; once opened, they are reused
	 * and never closed until the termination of the program */
	BoostHash<FontPPEMKey, std::array<TTF_Font*, 2>> ppem_to_font;
    
    /* Internal default font family that is used anytime an
     * empty/invalid family is requested */
    std::string defaultFamily;

	float fontScale;
	bool fontKerning;
	int fontHinting;
};

SharedFontState::SharedFontState(const Config &conf)
{
	p = new SharedFontStatePrivate;

	/* Parse font substitutions */
	for (size_t i = 0; i < conf.fontSubs.size(); ++i)
	{
		const std::string &raw = conf.fontSubs[i];
		size_t sepPos = raw.find_first_of('>');

		if (sepPos == std::string::npos)
			continue;

		std::string from = raw.substr(0, sepPos);
		std::string to   = raw.substr(sepPos+1);

		p->subs.insert(from, to);
	}
	
	p->fontScale = conf.fontScale;
	if (p->fontScale < 0.1f)
	{
		p->fontScale = 1.0f;
	}
	p->fontKerning = conf.fontKerning;
	p->fontHinting = conf.fontHinting;
}

SharedFontState::~SharedFontState()
{
	BoostHash<FontPPEMKey, std::array<TTF_Font*, 2>>::const_iterator iter;
	for (iter = p->ppem_to_font.cbegin(); iter != p->ppem_to_font.cend(); ++iter)
	{
		for (int i=0; i < iter->second.size(); i++)
			if (iter->second[i] != 0)
				TTF_CloseFont(iter->second[i]);
	}

	delete p;
}

static std::string decodeSfntName(const FT_SfntName &aname)
{
	std::string str = std::string((const char *)aname.string, (size_t)aname.string_len);
	if ((aname.platform_id == TT_PLATFORM_MICROSOFT && aname.encoding_id == TT_MS_ID_UNICODE_CS) || aname.platform_id == TT_PLATFORM_APPLE_UNICODE)
		try
		{
			str = Encoding::convertString(str, "UTF-16BE");
		} catch (Exception)
		{}
	else if (aname.platform_id == TT_PLATFORM_MICROSOFT && aname.encoding_id == TT_MS_ID_UCS_4)
		try
		{
			str = Encoding::convertString(str, "UTF-32BE");
		} catch (Exception)
		{}
	return str;
}

/* Generic Vita memory fix: read only the SFNT name table (a few KB) at
 * scan time instead of decoding the full face. The old path called
 * TTF_OpenFontRW per file, which permanently retains the entire TTF blob
 * (~33MB for a 6-font game) in the blob cache before a single glyph is
 * ever drawn. Full faces are still decoded on first real getFont use;
 * games that only render 1-2 faces never pay for the rest. */
static bool readSfntFamilyStyle(SDL_RWops &ops,
                                std::string &familyOut,
                                std::string &styleOut)
{
    const Sint64 fileSize = SDL_RWsize(&ops);
    if (fileSize < 12)
        return false;
    if (SDL_RWseek(&ops, 0, RW_SEEK_SET) < 0)
        return false;
    unsigned char header[12];
    if (SDL_RWread(&ops, header, 1, 12) != 12)
        return false;
    const uint32_t sfntVersion =
        (uint32_t(header[0]) << 24) | (uint32_t(header[1]) << 16) |
        (uint32_t(header[2]) << 8) | uint32_t(header[3]);
    if (sfntVersion != 0x00010000u && sfntVersion != 0x4F54544Fu &&
        sfntVersion != 0x74727565u && sfntVersion != 0x74746366u)
        return false;
    const unsigned numTables =
        (unsigned(header[4]) << 8) | unsigned(header[5]);
    if (numTables == 0 || numTables > 64)
        return false;
    uint32_t nameOffset = 0, nameLength = 0;
    for (unsigned i = 0; i < numTables; ++i)
    {
        unsigned char rec[16];
        if (SDL_RWread(&ops, rec, 1, 16) != 16)
            return false;
        if (rec[0] == 'n' && rec[1] == 'a' && rec[2] == 'm' && rec[3] == 'e')
        {
            nameOffset =
                (uint32_t(rec[8]) << 24) | (uint32_t(rec[9]) << 16) |
                (uint32_t(rec[10]) << 8) | uint32_t(rec[11]);
            nameLength =
                (uint32_t(rec[12]) << 24) | (uint32_t(rec[13]) << 16) |
                (uint32_t(rec[14]) << 8) | uint32_t(rec[15]);
            break;
        }
    }
    if (nameOffset == 0 || nameLength == 0 || nameLength > 65536)
        return false;
    if ((Sint64)nameOffset + (Sint64)nameLength > fileSize)
        return false;
    if (SDL_RWseek(&ops, (int)nameOffset, RW_SEEK_SET) < 0)
        return false;
    std::vector<unsigned char> nameTab(nameLength);
    if (SDL_RWread(&ops, nameTab.data(), 1, nameLength) != nameLength)
        return false;
    if (nameLength < 6)
        return false;
    const unsigned nameCount =
        (unsigned(nameTab[2]) << 8) | unsigned(nameTab[3]);
    const unsigned stringOffset =
        (unsigned(nameTab[4]) << 8) | unsigned(nameTab[5]);
    bool gotFamily = false, gotStyle = false;
    for (unsigned i = 0; i < nameCount && !(gotFamily && gotStyle); ++i)
    {
        const size_t recOff = 6 + size_t(i) * 12;
        if (recOff + 12 > nameLength)
            break;
        const unsigned platformID =
            (unsigned(nameTab[recOff]) << 8) | unsigned(nameTab[recOff + 1]);
        const unsigned encodingID =
            (unsigned(nameTab[recOff + 2]) << 8) | unsigned(nameTab[recOff + 3]);
        const unsigned nameID =
            (unsigned(nameTab[recOff + 6]) << 8) | unsigned(nameTab[recOff + 7]);
        if (nameID != 1 && nameID != 17 && (nameID != 2 || gotStyle))
            continue;
        if (nameID == 2 && gotStyle)
            continue;
        const unsigned strLen =
            (unsigned(nameTab[recOff + 8]) << 8) | unsigned(nameTab[recOff + 9]);
        const unsigned strOff =
            (unsigned(nameTab[recOff + 10]) << 8) | unsigned(nameTab[recOff + 11]);
        if (strLen == 0 || strLen > 512)
            continue;
        if (stringOffset + strOff + strLen > nameLength)
            continue;
        const unsigned char *strData = nameTab.data() + stringOffset + strOff;
        std::string decoded;
        if ((platformID == 3 && encodingID == 1) || platformID == 0)
        {
            try
            {
                std::string raw((const char *)strData, strLen);
                decoded = Encoding::convertString(raw, "UTF-16BE");
            } catch (Exception)
            {
                continue;
            }
        }
        else if (platformID == 1 && encodingID == 0)
        {
            decoded = std::string((const char *)strData, strLen);
        }
        else
        {
            continue;
        }
        if (decoded.empty())
            continue;
        if (nameID == 1 || nameID == 17)
        {
            if (!gotFamily)
            {
                familyOut = decoded;
                gotFamily = true;
            }
        }
        else
        {
            styleOut = decoded;
            gotStyle = true;
        }
    }
    if (!gotFamily)
        return false;
    if (!gotStyle)
        styleOut = "Regular";
    return true;
}

static bool isRegularStyle(const char *style)
{
	if (!style || !*style)
		return true;
	std::string s(style);
	std::transform(s.begin(), s.end(), s.begin(),
		[](unsigned char c){ return std::tolower(c); });
	return s == "regular" || s == "normal" || s == "book" || s == "roman" || s == "medium";
}

/* FreeType stream over the game file: FreeType reads only the tables it
 * needs to describe a face (name, head, cmap...), never the whole file. */
static unsigned long rwopsStreamRead(FT_Stream stream, unsigned long offset,
                                     unsigned char *buffer, unsigned long count)
{
	SDL_RWops *ops = static_cast<SDL_RWops *>(stream->descriptor.pointer);
	if (SDL_RWseek(ops, (Sint64)offset, RW_SEEK_SET) < 0)
		return count ? 0 : 1; /* count 0 = seek only: nonzero means error */
	if (!count)
		return 0;
	return (unsigned long)SDL_RWread(ops, buffer, 1, count);
}

static void rwopsStreamClose(FT_Stream) {}

/* Every face of a game font file, including each face of a collection
 * (.ttc / .otc), under every family name it carries: English and localized
 * ("MS Gothic" and "ＭＳ ゴシック"), as the user fonts folder does. Games ask
 * for either name, and Windows answers both. */
bool SharedFontState::registerGameFontFaces(SDL_RWops &ops,
                                            const std::string &filename)
{
	const Sint64 size = SDL_RWsize(&ops);
	if (size < 12)
		return false;
	FT_Library lib;
	if (FT_Init_FreeType(&lib))
		return false;

	FT_StreamRec stream = {};
	stream.size = (unsigned long)size;
	stream.descriptor.pointer = &ops;
	stream.read = rwopsStreamRead;
	stream.close = rwopsStreamClose;
	FT_Open_Args args = {};
	args.flags = FT_OPEN_STREAM;
	args.stream = &stream;

	long count = 0;
	FT_Face face;
	if (FT_Open_Face(lib, &args, -1, &face) == 0)
	{
		count = std::min<long>(face->num_faces, 64);
		FT_Done_Face(face);
	}

	int registered = 0;
	for (long i = 0; i < count; ++i)
	{
		if (FT_Open_Face(lib, &args, i, &face))
			continue;
		std::vector<std::string> families;
		if (face->family_name)
			families.push_back(face->family_name);
		if (FT_IS_SFNT(face))
		{
			for (FT_UInt n = 0, total = FT_Get_Sfnt_Name_Count(face); n < total; ++n)
			{
				FT_SfntName aname;
				if (FT_Get_Sfnt_Name(face, n, &aname) == 0 &&
				    (aname.name_id == TT_NAME_ID_FONT_FAMILY ||
				     aname.name_id == TT_NAME_ID_TYPOGRAPHIC_FAMILY))
					families.push_back(decodeSfntName(aname));
			}
		}
		const bool regular = isRegularStyle(face->style_name);
		for (std::string family : families)
		{
			std::transform(family.begin(), family.end(), family.begin(),
				[](unsigned char c){ return std::tolower(c); });
			if (family.empty())
				continue;
			FontSet &set = p->sets[family];
			if (regular && set.sfnt_regular.empty())
			{
				set.sfnt_regular = filename;
				set.sfnt_regular_index = i;
			}
			else if (!regular && set.sfnt_other.empty())
			{
				set.sfnt_other = filename;
				set.sfnt_other_index = i;
			}
			vitaDiagLog("FONT", "scan_register family=%s file=%s index=%ld regular=%d",
			            family.c_str(), filename.c_str(), i, (int)regular);
		}
		FT_Done_Face(face);
		++registered;
	}
	FT_Done_FreeType(lib);
	return registered > 0;
}

void SharedFontState::initFontSetCB(SDL_RWops &ops,
                                    const std::string &filename)
{
	if (registerGameFontFaces(ops, filename))
		return;

	std::string familyRaw, styleRaw;
	if (readSfntFamilyStyle(ops, familyRaw, styleRaw))
	{
		/* Fast path: family registered from the name table alone.
		 * No face decoded, no blob retained. */
		std::string family(familyRaw);
		std::string style(styleRaw);
		std::transform(family.begin(), family.end(), family.begin(),
			[](unsigned char c){ return std::tolower(c); });

		FontSet &set = p->sets[family];

		if (style == "Regular" && set.regular.empty())
			set.regular = filename;
		else if (style != "Regular" && set.other.empty())
			set.other = filename;

		FontSet &sfntSet = p->sets[family];
		if (style == "Regular" && sfntSet.sfnt_regular.empty())
			sfntSet.sfnt_regular = filename;
		else if (style != "Regular" && sfntSet.sfnt_other.empty())
			sfntSet.sfnt_other = filename;

		vitaDiagLog("FONT", "scan_register family=%s style=%s file=%s",
		            family.c_str(), style.c_str(), filename.c_str());
		return;
	}

	/* Header parse failed (e.g. TTC collection or unusual table
	 * layout): fall back to the full decode so the family still
	 * registers. Rare; cost is one blob, same as before. */
	TTF_Font *font = TTF_OpenFontRW(&ops, 0, 0);

	if (!font)
		return;

	std::string family = TTF_FontFaceFamilyName(font);
	std::string style = TTF_FontFaceStyleName(font);

	std::transform(family.begin(), family.end(), family.begin(),
		[](unsigned char c){ return std::tolower(c); });

	FontSet &set = p->sets[family];

	if (style == "Regular" && set.regular.empty())
		set.regular = filename;
	else if (style != "Regular" && set.other.empty())
		set.other = filename;

	FT_Face face = TTF_FONT_TO_FT_FACE(font);

	if (FT_IS_SFNT(face))
	{
		std::unordered_map<uint32_t, std::pair<std::string, std::string>> name_map;

		for (unsigned int i = 0, name_count = FT_Get_Sfnt_Name_Count(face); i < name_count; ++i)
		{
			FT_SfntName aname;
			if (FT_Get_Sfnt_Name(face, i, &aname))
				continue;
			uint32_t key = aname.platform_id;
			key <<= 16;
			key |= aname.language_id;
			switch (aname.name_id)
			{
				case TT_NAME_ID_FONT_FAMILY:
					name_map[key].first = decodeSfntName(aname);
					break;
				case TT_NAME_ID_FONT_SUBFAMILY:
					name_map[key].second = decodeSfntName(aname);
					break;
			}
		}

		for (const auto &entry : name_map)
		{
			const std::string &sfnt_family_raw = entry.second.first;
			const std::string &sfnt_style = entry.second.second;
			if (sfnt_family_raw.empty())
				continue;

			std::string sfnt_family(sfnt_family_raw);

			std::transform(sfnt_family.begin(), sfnt_family.end(), sfnt_family.begin(),
				[](unsigned char c){ return std::tolower(c); });

			FontSet &set = p->sets[sfnt_family];

			if (sfnt_style == "Regular" && set.sfnt_regular.empty())
				set.sfnt_regular = filename;
			else if (sfnt_style != "Regular" && set.sfnt_other.empty())
				set.sfnt_other = filename;
		}
	}

	TTF_CloseFont(font);
}

// https://github.com/wine-mirror/wine/blob/dc34fef45d491516fa8eaee45b2ae40faa7b0bfe/dlls/win32u/freetype.c

/* The following code was derived from Wine to emulate
 * Windows's font size selection behavior. */
 
/* We're not currently using yMax and yMin for anything,
 * but it could be useful later. */
typedef struct {
	TTF_Font *font;
	int ppem;
	short yMax;
	short yMin;
} Font_Container;

#define BYTE uint8_t
#define WORD uint16_t
#define DWORD uint32_t
#define UINT unsigned int
#define SHORT short
#define USHORT unsigned short
#define GDI_ERROR ~0u

#define MS_MAKE_TAG(ch0, ch1, ch2, ch3)                                                 \
                    ((uint32_t)(uint8_t)(ch0) | ((uint32_t)(uint8_t)(ch1) << 8) |       \
                    ((uint32_t)(uint8_t)(ch2) << 16) | ((uint32_t)(uint8_t)(ch3) << 24))
#define MS_VDMX_TAG MS_MAKE_TAG('V', 'D', 'M', 'X')

/* Wine's code suggests the tables are stored in big endian format. */
#define RTLUSHORTBYTESWAP(x) (uint16_t)((x >> 8) | (x << 8))
#define RTLULONGBYTESWAP(x) (((uint32_t)RTLUSHORTBYTESWAP((uint16_t)x) << 16) | RTLUSHORTBYTESWAP((uint16_t)(x >> 16)))

#if SDL_BYTEORDER == SDL_BIG_ENDIAN
#define GET_BE_WORD(x) (x)
#else
#define GET_BE_WORD(x) RTLUSHORTBYTESWAP(x)
#endif

static unsigned int freetype_get_font_data( Font_Container *font, uint32_t table,
                                            unsigned int offset, void *buf, unsigned int cbData)
{
	FT_Face ft_face = *(reinterpret_cast<FT_Face *>( font->font ));
	FT_ULong len;
	FT_Error err;

	if (!FT_IS_SFNT(ft_face)) return GDI_ERROR;

	if(!buf)
		len = 0;
	else
		len = cbData;

	/* MS tags differ in endianness from FT ones */
	table = RTLULONGBYTESWAP( table );

	/* make sure value of len is the value freetype says it needs */
	if (buf && len)
	{
		FT_ULong needed = 0;
		err = FT_Load_Sfnt_Table(ft_face, table, offset, NULL, &needed);
		if(!err && needed < len)
			len = needed;
	}
	err = FT_Load_Sfnt_Table(ft_face, table, offset, (FT_Byte*)buf, &len);
	if (err) /* Can't find table */
		return GDI_ERROR;
	return (int)len;
}

typedef struct {
	uint16_t version;
	uint16_t numRecs;
	uint16_t numRatios;
} VDMX_Header;

typedef struct {
	uint8_t bCharSet;
	uint8_t xRatio;
	uint8_t yStartRatio;
	uint8_t yEndRatio;
} Ratios;

typedef struct {
	uint16_t recs;
	uint8_t startsz;
	uint8_t endsz;
} VDMX_group;

typedef struct {
	uint16_t yPelHeight;
	uint16_t yMax;
	uint16_t yMin;
} VDMX_vTable;

static int load_VDMX(Font_Container *font, int height)
{
	VDMX_Header hdr;
	VDMX_group group;
	uint8_t devXRatio, devYRatio;
	unsigned short numRatios;
	unsigned int result, offset = -1;
	int i, ppem = 0;

	result = freetype_get_font_data(font, MS_VDMX_TAG, 0, &hdr, sizeof(hdr));

	if(result == GDI_ERROR) /* no vdmx table present, use linear scaling */
		return ppem;

	/* FIXME: need the real device aspect ratio */
	devXRatio = 1;
	devYRatio = 1;

	numRatios = GET_BE_WORD(hdr.numRatios);

	for(i = 0; i < numRatios; i++) {
		Ratios ratio;

		offset = sizeof(hdr) + (i * sizeof(Ratios));
		freetype_get_font_data(font, MS_VDMX_TAG, offset, &ratio, sizeof(Ratios));
		offset = -1;

		if (!ratio.bCharSet)
			continue;

		if((ratio.xRatio == 0 &&
			ratio.yStartRatio == 0 &&
			ratio.yEndRatio == 0) ||
		   (devXRatio == ratio.xRatio &&
			devYRatio >= ratio.yStartRatio &&
			devYRatio <= ratio.yEndRatio))
		{
			uint16_t group_offset;

			offset = sizeof(hdr) + numRatios * sizeof(ratio) + i * sizeof(group_offset);
			freetype_get_font_data(font, MS_VDMX_TAG, offset, &group_offset, sizeof(group_offset));
			offset = GET_BE_WORD(group_offset);
			break;
		}
	}

	if(offset == -1) return 0;

	if(freetype_get_font_data(font, MS_VDMX_TAG, offset, &group, sizeof(group)) != GDI_ERROR) {
		uint16_t recs;
		std::vector<VDMX_vTable> vTable;

		recs = GET_BE_WORD(group.recs);

		vTable.resize(recs);
		result = freetype_get_font_data(font, MS_VDMX_TAG, offset + sizeof(group), &vTable[0], recs * sizeof(VDMX_vTable));
		if(result == GDI_ERROR) /* Failed to retrieve vTable */
			return 0;

		for(i = 0; i < recs; i++) {
			VDMX_vTable &entry = vTable[i];
			short yMax = GET_BE_WORD(entry.yMax);
			short yMin = GET_BE_WORD(entry.yMin);
			ppem = GET_BE_WORD(entry.yPelHeight);

			if(yMax + -yMin == height) {
				font->yMax = yMax;
				font->yMin = yMin;
				break;
			}
			if(yMax + -yMin > height) {
				if(--i < 0) {
					ppem = 0;
					return 0; /* failed */
				}
				VDMX_vTable &entry = vTable[i];
				font->yMax = GET_BE_WORD(entry.yMax);
				font->yMin = GET_BE_WORD(entry.yMin);
				ppem = GET_BE_WORD(entry.yPelHeight);
				break;
			}
		}
		if(!font->yMax) /* ppem not found for height */
			ppem = 0;
	}

	return ppem;
}

/* Some fonts have large usWinDescent values, as a result of storing signed short
   in unsigned field. That's probably caused by sTypoDescent vs usWinDescent confusion in
   some font generation tools. */
static inline USHORT get_fixed_windescent(USHORT windescent)
{
    return abs((SHORT)windescent);
}

/* The bundled Liberation fonts have no VDMX table. For them use the table of the Windows
 * font they replace (same widths), picking a ppem the way load_VDMX does, so a size gives
 * the pixel size, line height and text width the game was made with. */
static int stand_in_VDMX(Font_Container *font, int height)
{
	FT_Face face = *(reinterpret_cast<FT_Face *>(font->font));
	const char *family = face->family_name ? face->family_name : "";
	const int16_t (*table)[2] = nullptr;
	if (!strcmp(family, "Liberation Sans")) table = vdmxArial;
	else if (!strcmp(family, "Liberation Serif")) table = vdmxTimesNewRoman;
	else if (!strcmp(family, "Liberation Mono")) table = vdmxCourierNew;
	if (!table || height <= 0)
		return 0;
	const int count = VDMX_LAST_PPEM - VDMX_FIRST_PPEM + 1;
	for (int i = 0; i < count; ++i) {
		int h = table[i][0] - table[i][1];
		if (h == height || (h > height && i > 0)) {
			if (h > height)
				--i;
			font->yMax = table[i][0];
			font->yMin = table[i][1];
			return VDMX_FIRST_PPEM + i;
		}
		if (h > height)
			return 0;
	}
	return 0;
}

#ifdef __vita__
/* Windows widths for a Liberation stand-in drawn at an unscaled ppem the table covers. */
static void useStandInWidths(TTF_Font *font, int ppem)
{
	FT_Face face = TTF_FONT_TO_FT_FACE(font);
	const char *family = face->family_name ? face->family_name : "";
	const uint8_t (*table)[CW_CODEPOINTS] = nullptr;
	if (!strcmp(family, "Liberation Sans")) table = cwArial;
	else if (!strcmp(family, "Liberation Serif")) table = cwTimesNewRoman;
	if (!table || ppem < CW_FIRST_PPEM || ppem > CW_LAST_PPEM ||
	    (int)face->size->metrics.x_ppem != ppem)
		return;
	vitaTtfUseTableAdvances(font, table[ppem - CW_FIRST_PPEM], cwCodepoints, CW_CODEPOINTS);
}
#endif

static int calc_ppem_for_height(Font_Container *font, int height)
{
	FT_Face ft_face = *(reinterpret_cast<FT_Face *>( font->font ));
	TT_OS2 *pOS2;
	TT_HoriHeader *pHori;

	int ppem;
	const int MAX_PPEM = (1 << 16) - 1;

	pOS2 = (TT_OS2 *)FT_Get_Sfnt_Table(ft_face, FT_SFNT_OS2);
	pHori = (TT_HoriHeader *)FT_Get_Sfnt_Table(ft_face, FT_SFNT_HHEA);

	if(height == 0)
		height = 16;

	/* Calc. height of EM square:
	 *
	 * For +ve lfHeight we have
	 * lfHeight = (winAscent + winDescent) * ppem / units_per_em
	 * Re-arranging gives:
	 * ppem = units_per_em * lfheight / (winAscent + winDescent)
	 *
	 * For -ve lfHeight we have
	 * |lfHeight| = ppem
	 * [i.e. |lfHeight| = (winAscent + winDescent - il) * ppem / units_per_em
	 * with il = winAscent + winDescent - units_per_em]
	 *
	 */

	if(height > 0) {
		USHORT windescent = get_fixed_windescent(pOS2->usWinDescent);
		int units;

		if(pOS2->usWinAscent + windescent == 0)
		{
			font->yMax = pHori->Ascender;
			font->yMin = pHori->Descender;
			units = pHori->Ascender - pHori->Descender;
		} else {
			font->yMax = pOS2->usWinAscent;
			font->yMin = -windescent;
			units = pOS2->usWinAscent + windescent;
		}
		/* Plain rounding, as Windows does. Wine (and PR 26) step down a ppem
		 * when the rounded size would exceed the height; measured on
		 * Windows 11, GDI does not (39-41 of 41 sizes for every font tested;
		 * the step-down matched 34-38, PR 26's rule about half). */
		ppem = (int)FT_MulDiv(ft_face->units_per_EM, height, units);

		if(ppem > MAX_PPEM) {
			//WARN("Ignoring too large height %d, ppem %d\n", height, ppem);
			ppem = 1;
		}
	}
	else if(height >= -MAX_PPEM)
		ppem = -height;
	else {
		//WARN("Ignoring too large height %d\n", height);
		ppem = 1;
	}

	return ppem;
}
/* /wine */

/* Generic Vita fallback pack: OFL metric-compatible substitutes for the
 * licensed Windows families games commonly request. Consulted only when the
 * requested family is absent from the game's own Fonts/ and from per-game
 * fontSub, so game intent always wins: a game that ships its own font uses
 * it untouched. Adding coverage for a new family is an engine update (one
 * TTF in assets/ plus one row here), never a per-game VPK edit. */
static const char *builtinFallbackFor(const std::string &family)
{
	struct Entry { const char *from; const char *to; };
	static const Entry table[] = {
		{ "times new roman", "liberation serif" },
		{ "times", "liberation serif" },
		{ "georgia", "liberation serif" },
		{ "palatino linotype", "liberation serif" },
		{ "courier new", "liberation mono" },
		{ "courier", "liberation mono" },
		{ "lucida console", "liberation mono" },
		{ "arial", "liberation sans" },
		{ "helvetica", "liberation sans" },
		{ "tahoma", "liberation sans" },
		{ "verdana", "liberation sans" },
		{ "trebuchet ms", "liberation sans" },
		{ "ms sans serif", "liberation sans" },
		{ "microsoft sans serif", "liberation sans" },
		{ "segoe ui", "liberation sans" },
		/* MS Gothic and MS Mincho draw Latin at exactly half an em per
		 * character, and games lay text out on that grid (Exit Fate's intro
		 * places every letter by hand; its dialogue fills the box at 10 px
		 * per letter). Kosugi has the same half-em Latin and a close look;
		 * Liberation Mono (0.6 em) would overflow such layouts. */
		{ "ms gothic", "kosugi" },
		{ "\xef\xbc\xad\xef\xbc\xb3 \xe3\x82\xb4\xe3\x82\xb7\xe3\x83\x83\xe3\x82\xaf", "kosugi" }, /* ＭＳ ゴシック */
		{ "ms mincho", "kosugi" },
		{ "\xef\xbc\xad\xef\xbc\xb3 \xe6\x98\x8e\xe6\x9c\x9d", "kosugi" }, /* ＭＳ 明朝 */
	};
	for (const Entry &e : table)
		if (family == e.from)
			return e.to;
	return 0;
}

/* Whether this build carries the engine fallback pack. */
static bool bundledFallbackPackAvailable()
{
#if !defined(MKXPZ_BUILD_XCODE) && !defined(MKXPZ_CJK_FONT)
	return true;
#else
	return false;
#endif
}

static SDL_RWops *openBundledByFamily(const char *family)
{
#ifndef MKXPZ_BUILD_XCODE
#ifndef MKXPZ_CJK_FONT
	std::string fam(family);
	if (fam == "liberation serif")
		return SDL_RWFromConstMem(___assets_liberation_serif_ttf,
		                          ___assets_liberation_serif_ttf_len);
	if (fam == "liberation mono")
		return SDL_RWFromConstMem(___assets_liberation_mono_ttf,
		                          ___assets_liberation_mono_ttf_len);
	if (fam == "kosugi")
		return SDL_RWFromConstMem(___assets_kosugi_ttf,
		                          ___assets_kosugi_ttf_len);
	if (fam == "liberation sans")
		return openBundledFont();
#endif
#endif
	return 0;
}

TTF_Font *SharedFontState::getFont(std::string family,
                                    int size, float hiresMult, int outline_size)
{
	vitaDiagLog("FONT", "get_begin family=%s size=%d hires=%.2f outline=%d",
	            family.c_str(), size, hiresMult, outline_size);
	std::transform(family.begin(), family.end(), family.begin(),
		[](unsigned char c){ return std::tolower(c); });

	if (family.empty())
		family = p->defaultFamily;

	/* Check for substitutions */
	if (p->subs.contains(family))
		family = p->subs[family];

	/* Find out if the font asset exists */
	const FontSet &req = p->sets[family];

	/* Bundled fallback target: set when the requested family is absent
	 * from the game's own Fonts/ and from per-game fontSub, but covered
	 * by the engine's generic fallback pack. */
	std::string bundledFamily;
	/* A font the player put in the HardRPG fonts folder: the exact font
	 * the game asks for, when the game does not ship it. */
	const SharedFontStatePrivate::UserFont *userFont = nullptr;
	if (req->empty())
	{
		auto userIt = p->userFonts.find(family);
		if (userIt != p->userFonts.end())
			userFont = &userIt->second;
	}
	if (userFont)
	{
		vitaDiagLog("FONT", "user_font family=%s file=%s index=%ld",
		            family.c_str(), userFont->path.c_str(), userFont->index);
	}
	else if (req->empty())
	{
		/* Absent from the game's own Fonts/ and from per-game fontSub:
		 * consult the generic engine fallback pack before the built-in
		 * default, so game files always win and unlicensed requests still
		 * resolve. Log each substitution for diagnosability. */
		const char *target = builtinFallbackFor(family);
		if (target)
		{
			vitaDiagLog("FONT", "builtin_sub family=%s target=%s",
			            family.c_str(), target);
			bundledFamily = target;
			family = bundledFamily;
		}
		else
		{
			/* Doesn't exist; use built-in font */
			family = "";
		}
	}

	FontSizeKey key(family, size);

	TTF_Font *font;
	int &ppem = p->size_to_ppem[key];
	int ppemMult;
	
	if (ppem != 0)
	{
		ppemMult = std::max<int>(ppem * hiresMult, 1);
		auto &group = p->ppem_to_font[FontPPEMKey(family, fontPoolKey(ppemMult, size))];
		if(outline_size == 0)
			font = group[0];
		else
			font = group[1];
		
		if (font)
		{
			if(outline_size && TTF_GetFontOutline(font) != outline_size)
				TTF_SetFontOutline(font, outline_size);
			return font;
		}
	}
	
	/* Not in pool; open new handle */
	SDL_RWops *ops;
	long faceIndex = 0;

	if (userFont)
	{
		ops = SDL_RWFromFile(userFont->path.c_str(), "rb");
		faceIndex = userFont->index;
		if (!ops)
		{
			/* Removed since startup: use the built-in font. */
			vitaDiagLog("FONT", "user_font_missing file=%s", userFont->path.c_str());
			faceIndex = 0;
			family = "";
			key = FontSizeKey(family, size);
			ops = openBundledFont();
		}
	}
	else if (family.empty())
	{
		/* Built-in font */
		ops = openBundledFont();
	}
	else if (!bundledFamily.empty())
	{
		/* Generic engine fallback pack (embedded TTF) */
		ops = openBundledByFamily(bundledFamily.c_str());
		if (!ops)
		{
			/* Pack unavailable in this build flavor (e.g. CJK-only):
			 * degrade to the built-in font rather than failing. */
			vitaDiagLog("FONT", "builtin_sub_unavailable family=%s",
			            bundledFamily.c_str());
			bundledFamily.clear();
			family = "";
			key = FontSizeKey(family, size);
			ops = openBundledFont();
		}
	}
	else
	{
		/* Use 'other' path as alternative in case
		 * we have no 'regular' styled font asset */
		const char *path = req->c_str();
		faceIndex = req.faceIndex();

		ops = SDL_AllocRW();
		try{
			shState->fileSystem().openReadRaw(*ops, path, true);
		} catch (const Exception &e) {
			SDL_FreeRW(ops);
			p->size_to_ppem.remove(key);
			throw e;
		}
	}

	/* Try to compute the size the same way Windows does. */
	font = TTF_OpenFontIndexRW(ops, 1, 0, faceIndex);
	vitaDiagLog("FONT", "open_return font=%p family=%s size=%d",
	            (void *)font, family.c_str(), size);

#ifdef __vita__
	/* The full Lolita face is about 12 MiB.  Keeping a second decoded face
	 * alive can exceed the Vita newlib heap after Ruby/game data is loaded.
	 * Prefer the embedded face for this platform when the requested face cannot
	 * be allocated; desktop builds retain the original font-selection behavior. */
	if (!font)
	{
		vitaDiagLog("FONT", "fallback_embedded family=%s size=%d", family.c_str(), size);
		ops = openBundledFont();
		font = TTF_OpenFontRW(ops, 1, 0);
		vitaDiagLog("FONT", "fallback_embedded_return font=%p", (void *)font);
	}
#endif

	if (font)
	{
		FT_Face face = TTF_FONT_TO_FT_FACE(font);
		vitaDiagLog("FONT", "face flags=0x%lx scalable=%d",
		            (unsigned long)face->face_flags, FT_IS_SCALABLE(face) ? 1 : 0);
		/* This is should always be true, but we may as well check... */
		if (FT_IS_SCALABLE( face ))
		{
			/* Cell height Windows scales advances by (see vitaTtfUseWindowsAdvances):
			 * the requested size, 0 for a VDMX ppem, -1 for a Liberation stand-in. */
			double winCell = double(size) * p->fontScale * hiresMult;
			Font_Container c = { 0 };
			c.font = font;
			c.ppem = load_VDMX(&c, size);
			if (c.ppem)
				winCell = 0;
			if (!c.ppem && (c.ppem = stand_in_VDMX(&c, size)))
				winCell = -1;
			if (!c.ppem)
				c.ppem = calc_ppem_for_height( &c, size );
			if (ppem == 0)
			{
				ppem = std::max<int>(c.ppem * p->fontScale, 1);
				ppemMult = std::max<int>(ppem * hiresMult, 1);
			}
			vitaDiagLog("FONT", "set_size_begin ppem=%d ppemMult=%d",
			            ppem, ppemMult);
			if (TTF_SetFontSize(font, ppemMult))
			{
				vitaDiagLog("FONT", "set_size_failed error=%s", SDL_GetError());
				TTF_CloseFont(font);
				font = 0;
			}
			else
			{
				vitaDiagLog("FONT", "set_size_ok ppemMult=%d", ppemMult);
#ifdef __vita__
				/* Liberation stand-ins keep FreeType's widths: Windows takes
				 * the real font's hdmx widths, which they do not have. */
				if (winCell >= 0)
					vitaTtfUseWindowsAdvances(font, winCell);
				else
					useStandInWidths(font, ppemMult);
#endif
			}
		} else {
			/* Someone must have renamed a non-scalable font file to ttf or otf.
			 * Wine has a scaling setup for these, but I'll just fall back to
			 * the mkxp method for now. */
			if (ppem == 0)
			{
				ppem = std::max<int>(size * p->fontScale, 5);
				ppemMult = std::max<int>(ppem * hiresMult, 1);
			}
			vitaDiagLog("FONT", "set_size_begin_non_scalable ppem=%d ppemMult=%d",
			            ppem, ppemMult);
			if (TTF_SetFontSize(font, ppemMult))
			{
				vitaDiagLog("FONT", "set_size_failed_non_scalable error=%s",
				            SDL_GetError());
				TTF_CloseFont(font);
				font = 0;
			}
			else
				vitaDiagLog("FONT", "set_size_ok_non_scalable ppemMult=%d", ppemMult);
		}
		if (font)
		{
			/* RGSS doesn't use font hinting */
			TTF_SetFontHinting(font, p->fontHinting);
		}
	}
	
	if (!font)
	{
		vitaDiagLog("FONT", "get_failed family=%s size=%d error=%s",
		            family.c_str(), size, SDL_GetError());
		p->size_to_ppem.remove(key);
		throw Exception(Exception::SDLError, "%s", SDL_GetError());
	}
	
	auto &group = p->ppem_to_font[FontPPEMKey(family,
		fontPoolKey(std::max<int>(ppem * hiresMult, 1), size))];
	if(outline_size == 0)
	{
		group[0] = font;
	} else {
		if(TTF_GetFontOutline(font) != outline_size)
			TTF_SetFontOutline(font, outline_size);
		group[1] = font;
	}
	
	if (!p->fontKerning)
		TTF_SetFontKerning(font, 0);
	
	return font;
}

std::string SharedFontState::userFontDir()
{
#ifdef __vita__
	return "ux0:/data/hardrpg/fonts";
#else
	const char *dir = getenv("HARDRPG_FONTS_DIR");
	return dir ? dir : "";
#endif
}

/* HardRPG user fonts. HardRPG ships no licensed fonts; a player who owns
 * the exact font a game wants (say MS Gothic from their PC) copies the file
 * into one folder and every game that asks for it, without shipping it,
 * gets it. Each face of a collection (.ttc) is registered under all of its
 * family names (English and localized, e.g. "MS Gothic" and "ＭＳ ゴシック").
 * Only the name tables are read here; a font is loaded when first drawn. */
int SharedFontState::initUserFonts(const std::string &dir)
{
	if (dir.empty())
		return 0;
	DIR *d = opendir(dir.c_str());
	if (!d)
		return 0;
	FT_Library lib;
	if (FT_Init_FreeType(&lib))
	{
		closedir(d);
		return 0;
	}

	int faces = 0;
	while (dirent *entry = readdir(d))
	{
		const std::string name = entry->d_name;
		const size_t dot = name.rfind('.');
		if (dot == std::string::npos)
			continue;
		std::string ext = name.substr(dot + 1);
		std::transform(ext.begin(), ext.end(), ext.begin(),
			[](unsigned char c){ return std::tolower(c); });
		if (ext != "ttf" && ext != "otf" && ext != "ttc" && ext != "otc")
			continue;

		const std::string path = dir + "/" + name;
		FT_Face face;
		if (FT_New_Face(lib, path.c_str(), -1, &face))
			continue;
		const long count = std::min<long>(face->num_faces, 64);
		FT_Done_Face(face);

		for (long i = 0; i < count; ++i)
		{
			if (FT_New_Face(lib, path.c_str(), i, &face))
				continue;
			std::vector<std::string> families;
			if (face->family_name)
				families.push_back(face->family_name);
			if (FT_IS_SFNT(face))
			{
				for (FT_UInt n = 0, total = FT_Get_Sfnt_Name_Count(face); n < total; ++n)
				{
					FT_SfntName aname;
					if (FT_Get_Sfnt_Name(face, n, &aname) == 0 &&
					    (aname.name_id == TT_NAME_ID_FONT_FAMILY ||
					     aname.name_id == TT_NAME_ID_TYPOGRAPHIC_FAMILY))
						families.push_back(decodeSfntName(aname));
				}
			}
			const bool regular = isRegularStyle(face->style_name);
			for (std::string family : families)
			{
				std::transform(family.begin(), family.end(), family.begin(),
					[](unsigned char c){ return std::tolower(c); });
				if (family.empty())
					continue;
				auto it = p->userFonts.find(family);
				/* First file wins, except that a regular face replaces
				 * a bold or italic one. */
				if (it != p->userFonts.end() && (it->second.regular || !regular))
					continue;
				SharedFontStatePrivate::UserFont font;
				font.path = path;
				font.index = i;
				font.regular = regular;
				p->userFonts[family] = font;
				vitaDiagLog("FONT", "user_register family=%s file=%s index=%ld regular=%d",
				            family.c_str(), path.c_str(), i, (int)regular);
			}
			FT_Done_Face(face);
			++faces;
		}
	}
	FT_Done_FreeType(lib);
	closedir(d);
	vitaDiagLog("FONT", "user_fonts dir=%s faces=%d families=%lu",
	            dir.c_str(), faces, (unsigned long)p->userFonts.size());
	return faces;
}

bool SharedFontState::fontPresent(std::string family, bool withFallbackPack) const
{
	std::transform(family.begin(), family.end(), family.begin(),
		[](unsigned char c){ return std::tolower(c); });

	/* Check for substitutions */
	if (p->subs.contains(family))
		family = p->subs[family];

	const FontSet &set = p->sets[family];

	if (!set->empty())
		return true;

	if (p->userFonts.count(family))
		return true;

	/* getFont() draws these families with the engine fallback pack, so a
	 * names list such as ["MS Gothic", "Courier New"] should pick them
	 * instead of skipping to the default face. */
	return withFallbackPack && bundledFallbackPackAvailable() &&
	       builtinFallbackFor(family) != 0;
}

TTF_Font *SharedFontState::openBundled(int size)
{
	SDL_RWops *ops = openBundledFont();

	return TTF_OpenFontRW(ops, 1, size);
}

void SharedFontState::setDefaultFontFamily(const std::string &family) {
    p->defaultFamily = family;
}

static bool pickExistingFontName(const std::vector<std::string> &names,
                          std::string &out,
                          const SharedFontState &sfs,
                          bool withFallbackPack = true)
{
	/* Note: In RMXP, a names array with no existing entry
	 * results in no text being drawn at all (same for "" and []);
	 * we can't replicate this in mkxp due to the default substitute. */

	for (size_t i = 0; i < names.size(); ++i)
	{
		if (sfs.fontPresent(names[i], withFallbackPack))
		{
			if (out == names[i])
				return false;
			out = names[i];
			return true;
		}
		else
		{
			/* Once per name: games set font names while they draw (damage
			 * popups do it on every hit), and on the Vita each log line is a
			 * write to the memory card, about 40 ms. */
			static std::unordered_set<std::string> reported;
			if (reported.insert(names[i]).second)
			{
				if (i == 0)
				{
					Debug() << "Primary font not found:" << names[i];
				}
				else
				{
					Debug() << "Fallback font not found:" << names[i];
				}
			}
		}
	}

	if (out[0] == '\0')
		return false;
	out = "";
	return true;
}


struct FontPrivate
{
	std::string name;
	int size;
	float hiresMult;
	bool bold;
	bool italic;
	bool outline;
	bool shadow;
	Color *color;
	Color *outColor;

	Color colorTmp;
	Color outColorTmp;

	static std::string defaultName;
	static int defaultSize;
	static bool defaultBold;
	static bool defaultItalic;
	static bool defaultOutline;
	static bool defaultShadow;
	static Color *defaultColor;
	static Color *defaultOutColor;

	static Color defaultColorTmp;
	static Color defaultOutColorTmp;

	static std::vector<std::string> initialDefaultNames;

	/* The actual font is opened as late as possible
	 * (when it is queried by a Bitmap), prior it is
	 * set to null */
	TTF_Font *sdlFont;
	TTF_Font *sdlFontOutline;
    
    bool isSolid;

	FontPrivate(int size)
	    : size(size),
	      hiresMult(1.0f),
	      bold(defaultBold),
	      italic(defaultItalic),
	      outline(defaultOutline),
	      shadow(defaultShadow),
	      color(&colorTmp),
	      outColor(&outColorTmp),
	      colorTmp(*defaultColor),
	      outColorTmp(*defaultOutColor),
	      sdlFont(0),
	      sdlFontOutline(0),
          isSolid(false)
	{}

	FontPrivate(const FontPrivate &other)
	    : name(other.name),
	      size(other.size),
	      hiresMult(1.0f),
	      bold(other.bold),
	      italic(other.italic),
	      outline(other.outline),
	      shadow(other.shadow),
	      color(&colorTmp),
	      outColor(&outColorTmp),
	      colorTmp(*other.color),
	      outColorTmp(*other.outColor),
	      sdlFont(other.sdlFont),
	      sdlFontOutline(other.sdlFontOutline),
          isSolid(false)
	{}

	void operator=(const FontPrivate &o)
	{
		if (size != o.size || name != o.name)
		{
			sdlFont = 0;
			sdlFontOutline = 0;
		}
		if (hiresMult == o.hiresMult)
		{
			sdlFont = sdlFont == 0 ? o.sdlFont : sdlFont;
			sdlFontOutline = sdlFontOutline == 0 ? o.sdlFontOutline : sdlFontOutline;
		}

		 name     =  o.name;
		 size     =  o.size;
		 bold     =  o.bold;
		 italic   =  o.italic;
		 outline  =  o.outline;
		 shadow   =  o.shadow;
		*color    = *o.color;
		*outColor = *o.outColor;

        isSolid = o.isSolid;
	}
};

std::string FontPrivate::defaultName     = "Arial";
int         FontPrivate::defaultSize     = 22;
bool        FontPrivate::defaultBold     = false;
bool        FontPrivate::defaultItalic   = false;
bool        FontPrivate::defaultOutline  = false; /* Inited at runtime */
bool        FontPrivate::defaultShadow   = false; /* Inited at runtime */
Color      *FontPrivate::defaultColor    = &FontPrivate::defaultColorTmp;
Color      *FontPrivate::defaultOutColor = &FontPrivate::defaultOutColorTmp;

Color FontPrivate::defaultColorTmp(255, 255, 255, 255);
Color FontPrivate::defaultOutColorTmp(0, 0, 0, 128);

std::vector<std::string> FontPrivate::initialDefaultNames;

bool Font::isSolid() const {
    return p->isSolid;
}

bool Font::doesExist(const char *name)
{
	if (!name)
		return false;

	return shState->fontState().fontPresent(name);
}

Font::Font(const std::vector<std::string> *names,
           int size)
{
	p = new FontPrivate(size ? size : FontPrivate::defaultSize);

	if (names)
		setName(*names);
	else
		p->name = FontPrivate::defaultName;
}

Font::Font(const Font &other)
{
	p = new FontPrivate(*other.p);
}

Font::~Font()
{
	delete p;
}

const Font &Font::operator=(const Font &o)
{
	*p = *o.p;

	return o;
}

void Font::setName(const std::vector<std::string> &names)
{
	if (pickExistingFontName(names, p->name, shState->fontState()))
	{
		p->sdlFont = 0;
		p->sdlFontOutline = 0;
	}
	p->isSolid = strcmp(p->name.c_str(), "") && shState->config().fontIsSolid(p->name.c_str());
}

void Font::setSize(int value, bool checkIllegal)
{
	if (p->size == value)
		return;

	/* Catch illegal values (according to RMXP) */
	if (value < 6 || value > 96) {
		if (checkIllegal) {
			throw Exception(Exception::ArgumentError, "%s", "bad value for size");
		}
	}

	p->size = value;
	p->sdlFont = 0;
	p->sdlFontOutline = 0;
}

void Font::setHiresMult(float value)
{
	if (p->hiresMult == value)
		return;

	p->hiresMult = value;
	p->sdlFont = 0;
	p->sdlFontOutline = 0;
}

static void guardDisposed() {}

DEF_ATTR_RD_SIMPLE(Font, Size, int, p->size)

DEF_ATTR_SIMPLE(Font, Bold,     bool,    p->bold)
DEF_ATTR_SIMPLE(Font, Italic,   bool,    p->italic)
DEF_ATTR_SIMPLE(Font, Shadow,   bool,    p->shadow)
DEF_ATTR_SIMPLE(Font, Outline,  bool,    p->outline)
DEF_ATTR_SIMPLE(Font, Color,    Color&, *p->color)
DEF_ATTR_SIMPLE(Font, OutColor, Color&, *p->outColor)

DEF_ATTR_SIMPLE_STATIC(Font, DefaultSize,     int,     FontPrivate::defaultSize)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultBold,     bool,    FontPrivate::defaultBold)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultItalic,   bool,    FontPrivate::defaultItalic)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultShadow,   bool,    FontPrivate::defaultShadow)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultOutline,  bool,    FontPrivate::defaultOutline)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultColor,    Color&, *FontPrivate::defaultColor)
DEF_ATTR_SIMPLE_STATIC(Font, DefaultOutColor, Color&, *FontPrivate::defaultOutColor)

void Font::setDefaultName(const std::vector<std::string> &names,
                          const SharedFontState &sfs)
{
	pickExistingFontName(names, FontPrivate::defaultName, sfs);
}

const std::vector<std::string> &Font::getInitialDefaultNames()
{
	return FontPrivate::initialDefaultNames;
}

void Font::initDynAttribs()
{
	p->color = new Color(p->colorTmp);

	if (rgssVer >= 3)
		p->outColor = new Color(p->outColorTmp);;
}

void Font::initDefaultDynAttribs()
{
	FontPrivate::defaultColor = new Color(FontPrivate::defaultColorTmp);

	if (rgssVer >= 3)
		FontPrivate::defaultOutColor = new Color(FontPrivate::defaultOutColorTmp);
}

void Font::initDefaults(const SharedFontState &sfs)
{
	std::vector<std::string> &names = FontPrivate::initialDefaultNames;

	switch (rgssVer)
	{
	case 1 :
		// FIXME: Japanese version has "MS PGothic" instead
		names.push_back("Arial");
		break;

	case 2 :
		names.push_back("UmePlus Gothic");
		names.push_back("MS Gothic");
		names.push_back("Courier New");
		FontPrivate::defaultSize = 20;
		break;

	default:
	case 3 :
		names.push_back("VL Gothic");
		FontPrivate::defaultSize = 24;
	}

	/* The engine's own defaults keep the plain default face when none of
	 * these is really installed. Only names a game sets itself may pick
	 * the fallback pack: RGSS2's list includes MS Gothic and Courier New,
	 * and every VX game would otherwise switch to a monospace face. */
	pickExistingFontName(names, FontPrivate::defaultName, sfs, false);

	FontPrivate::defaultOutline = (rgssVer >= 3 ? true : false);
	FontPrivate::defaultShadow  = (rgssVer == 2 ? true : false);
}

TTF_Font *Font::getSdlFont(int outline_size)
{
	TTF_Font **font;
	if (outline_size == 0)
		font = &p->sdlFont;
	else
		font = &p->sdlFontOutline;

	if (!*font)
		*font = shState->fontState().getFont(p->name.c_str(),
		                                     p->size, p->hiresMult, outline_size);

	if(outline_size && TTF_GetFontOutline(*font) != outline_size)
		TTF_SetFontOutline(*font, outline_size);

	int style = TTF_STYLE_NORMAL;

	if (p->bold)
		style |= TTF_STYLE_BOLD;

	if (p->italic)
		style |= TTF_STYLE_ITALIC;

	TTF_SetFontStyle(*font, style);

	return *font;
}
