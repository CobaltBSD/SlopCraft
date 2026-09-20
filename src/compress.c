/* compress.c - DEFLATE decoder (RFC 1951), zlib/gzip wrappers, and a DEFLATE encoder that is a port of zlib 1.2.8
 * (deflate.c deflate_slow / longest_match / fill_window and trees.c), the zlib that JDK 8 bundles behind
 * java.util.zip.Deflater. zlib_compress = RegionFile chunks (DeflaterOutputStream, zlib wrapper) and gzip_compress =
 * CompressedStreamTools.writeCompressed (GZIPOutputStream) produce byte-for-byte the output of vanilla's Deflater at
 * DEFAULT_COMPRESSION (level 6: good 8, lazy 16, nice 128, chain 128; windowBits 15, memLevel 8, default strategy).
 * Java feeds the input in pieces with Z_NO_FLUSH and then Z_FINISH; zlib's output does not depend on those piece
 * boundaries, so the whole input is compressed in one pass (tests/test_deflate.c checks both, and every chunk and
 * .dat file vanilla wrote in the test worlds). Everything is reentrant: all state lives in a per-call Deflate
 * struct and the tables below are constant (generated from zlib's tr_static_init / make_crc_table). */
#include "util.h"
#include <string.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ constant tables */
typedef struct { union { uint16_t freq, code; } fc; union { uint16_t dad, len; } dl; } CtData;   /* trees.c ct_data */

static const uint32_t crc_table[256] = {
    0x00000000u,0x77073096u,0xEE0E612Cu,0x990951BAu,0x076DC419u,0x706AF48Fu,0xE963A535u,0x9E6495A3u,
    0x0EDB8832u,0x79DCB8A4u,0xE0D5E91Eu,0x97D2D988u,0x09B64C2Bu,0x7EB17CBDu,0xE7B82D07u,0x90BF1D91u,
    0x1DB71064u,0x6AB020F2u,0xF3B97148u,0x84BE41DEu,0x1ADAD47Du,0x6DDDE4EBu,0xF4D4B551u,0x83D385C7u,
    0x136C9856u,0x646BA8C0u,0xFD62F97Au,0x8A65C9ECu,0x14015C4Fu,0x63066CD9u,0xFA0F3D63u,0x8D080DF5u,
    0x3B6E20C8u,0x4C69105Eu,0xD56041E4u,0xA2677172u,0x3C03E4D1u,0x4B04D447u,0xD20D85FDu,0xA50AB56Bu,
    0x35B5A8FAu,0x42B2986Cu,0xDBBBC9D6u,0xACBCF940u,0x32D86CE3u,0x45DF5C75u,0xDCD60DCFu,0xABD13D59u,
    0x26D930ACu,0x51DE003Au,0xC8D75180u,0xBFD06116u,0x21B4F4B5u,0x56B3C423u,0xCFBA9599u,0xB8BDA50Fu,
    0x2802B89Eu,0x5F058808u,0xC60CD9B2u,0xB10BE924u,0x2F6F7C87u,0x58684C11u,0xC1611DABu,0xB6662D3Du,
    0x76DC4190u,0x01DB7106u,0x98D220BCu,0xEFD5102Au,0x71B18589u,0x06B6B51Fu,0x9FBFE4A5u,0xE8B8D433u,
    0x7807C9A2u,0x0F00F934u,0x9609A88Eu,0xE10E9818u,0x7F6A0DBBu,0x086D3D2Du,0x91646C97u,0xE6635C01u,
    0x6B6B51F4u,0x1C6C6162u,0x856530D8u,0xF262004Eu,0x6C0695EDu,0x1B01A57Bu,0x8208F4C1u,0xF50FC457u,
    0x65B0D9C6u,0x12B7E950u,0x8BBEB8EAu,0xFCB9887Cu,0x62DD1DDFu,0x15DA2D49u,0x8CD37CF3u,0xFBD44C65u,
    0x4DB26158u,0x3AB551CEu,0xA3BC0074u,0xD4BB30E2u,0x4ADFA541u,0x3DD895D7u,0xA4D1C46Du,0xD3D6F4FBu,
    0x4369E96Au,0x346ED9FCu,0xAD678846u,0xDA60B8D0u,0x44042D73u,0x33031DE5u,0xAA0A4C5Fu,0xDD0D7CC9u,
    0x5005713Cu,0x270241AAu,0xBE0B1010u,0xC90C2086u,0x5768B525u,0x206F85B3u,0xB966D409u,0xCE61E49Fu,
    0x5EDEF90Eu,0x29D9C998u,0xB0D09822u,0xC7D7A8B4u,0x59B33D17u,0x2EB40D81u,0xB7BD5C3Bu,0xC0BA6CADu,
    0xEDB88320u,0x9ABFB3B6u,0x03B6E20Cu,0x74B1D29Au,0xEAD54739u,0x9DD277AFu,0x04DB2615u,0x73DC1683u,
    0xE3630B12u,0x94643B84u,0x0D6D6A3Eu,0x7A6A5AA8u,0xE40ECF0Bu,0x9309FF9Du,0x0A00AE27u,0x7D079EB1u,
    0xF00F9344u,0x8708A3D2u,0x1E01F268u,0x6906C2FEu,0xF762575Du,0x806567CBu,0x196C3671u,0x6E6B06E7u,
    0xFED41B76u,0x89D32BE0u,0x10DA7A5Au,0x67DD4ACCu,0xF9B9DF6Fu,0x8EBEEFF9u,0x17B7BE43u,0x60B08ED5u,
    0xD6D6A3E8u,0xA1D1937Eu,0x38D8C2C4u,0x4FDFF252u,0xD1BB67F1u,0xA6BC5767u,0x3FB506DDu,0x48B2364Bu,
    0xD80D2BDAu,0xAF0A1B4Cu,0x36034AF6u,0x41047A60u,0xDF60EFC3u,0xA867DF55u,0x316E8EEFu,0x4669BE79u,
    0xCB61B38Cu,0xBC66831Au,0x256FD2A0u,0x5268E236u,0xCC0C7795u,0xBB0B4703u,0x220216B9u,0x5505262Fu,
    0xC5BA3BBEu,0xB2BD0B28u,0x2BB45A92u,0x5CB36A04u,0xC2D7FFA7u,0xB5D0CF31u,0x2CD99E8Bu,0x5BDEAE1Du,
    0x9B64C2B0u,0xEC63F226u,0x756AA39Cu,0x026D930Au,0x9C0906A9u,0xEB0E363Fu,0x72076785u,0x05005713u,
    0x95BF4A82u,0xE2B87A14u,0x7BB12BAEu,0x0CB61B38u,0x92D28E9Bu,0xE5D5BE0Du,0x7CDCEFB7u,0x0BDBDF21u,
    0x86D3D2D4u,0xF1D4E242u,0x68DDB3F8u,0x1FDA836Eu,0x81BE16CDu,0xF6B9265Bu,0x6FB077E1u,0x18B74777u,
    0x88085AE6u,0xFF0F6A70u,0x66063BCAu,0x11010B5Cu,0x8F659EFFu,0xF862AE69u,0x616BFFD3u,0x166CCF45u,
    0xA00AE278u,0xD70DD2EEu,0x4E048354u,0x3903B3C2u,0xA7672661u,0xD06016F7u,0x4969474Du,0x3E6E77DBu,
    0xAED16A4Au,0xD9D65ADCu,0x40DF0B66u,0x37D83BF0u,0xA9BCAE53u,0xDEBB9EC5u,0x47B2CF7Fu,0x30B5FFE9u,
    0xBDBDF21Cu,0xCABAC28Au,0x53B39330u,0x24B4A3A6u,0xBAD03605u,0xCDD70693u,0x54DE5729u,0x23D967BFu,
    0xB3667A2Eu,0xC4614AB8u,0x5D681B02u,0x2A6F2B94u,0xB40BBE37u,0xC30C8EA1u,0x5A05DF1Bu,0x2D02EF8Du
};
static const uint8_t dist_code_tab[512] = {
    0,1,2,3,4,4,5,5,6,6,6,6,7,7,7,7,8,8,8,8,
    8,8,8,8,9,9,9,9,9,9,9,9,10,10,10,10,10,10,10,10,
    10,10,10,10,10,10,10,10,11,11,11,11,11,11,11,11,11,11,11,11,
    11,11,11,11,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,
    12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,13,13,13,13,
    13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
    13,13,13,13,13,13,13,13,14,14,14,14,14,14,14,14,14,14,14,14,
    14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,
    14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,14,
    14,14,14,14,14,14,14,14,14,14,14,14,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,0,0,16,17,
    18,18,19,19,20,20,20,20,21,21,21,21,22,22,22,22,22,22,22,22,
    23,23,23,23,23,23,23,23,24,24,24,24,24,24,24,24,24,24,24,24,
    24,24,24,24,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,
    26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,
    26,26,26,26,26,26,26,26,26,26,26,26,27,27,27,27,27,27,27,27,
    27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,
    27,27,27,27,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,
    28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,
    28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,28,
    28,28,28,28,28,28,28,28,29,29,29,29,29,29,29,29,29,29,29,29,
    29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,
    29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,29,
    29,29,29,29,29,29,29,29,29,29,29,29
};
static const uint8_t length_code_tab[256] = {
    0,1,2,3,4,5,6,7,8,8,9,9,10,10,11,11,12,12,12,12,
    13,13,13,13,14,14,14,14,15,15,15,15,16,16,16,16,16,16,16,16,
    17,17,17,17,17,17,17,17,18,18,18,18,18,18,18,18,19,19,19,19,
    19,19,19,19,20,20,20,20,20,20,20,20,20,20,20,20,20,20,20,20,
    21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,22,22,22,22,
    22,22,22,22,22,22,22,22,22,22,22,22,23,23,23,23,23,23,23,23,
    23,23,23,23,23,23,23,23,24,24,24,24,24,24,24,24,24,24,24,24,
    24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,24,
    25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,25,
    25,25,25,25,25,25,25,25,25,25,25,25,26,26,26,26,26,26,26,26,
    26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,26,
    26,26,26,26,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,
    27,27,27,27,27,27,27,27,27,27,27,27,27,27,27,28
};
static const int base_length[29] = {
    0,1,2,3,4,5,6,7,8,10,12,14,16,20,24,28,32,40,48,56,
    64,80,96,112,128,160,192,224,0
};
static const int base_dist[30] = {
    0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,
    192,256,384,512,768,1024,1536,2048,3072,4096,6144,8192,12288,16384,24576
};
static const CtData static_ltree[288] = {
    {{12},{8}},{{140},{8}},{{76},{8}},{{204},{8}},{{44},{8}},{{172},{8}},{{108},{8}},{{236},{8}},
    {{28},{8}},{{156},{8}},{{92},{8}},{{220},{8}},{{60},{8}},{{188},{8}},{{124},{8}},{{252},{8}},
    {{2},{8}},{{130},{8}},{{66},{8}},{{194},{8}},{{34},{8}},{{162},{8}},{{98},{8}},{{226},{8}},
    {{18},{8}},{{146},{8}},{{82},{8}},{{210},{8}},{{50},{8}},{{178},{8}},{{114},{8}},{{242},{8}},
    {{10},{8}},{{138},{8}},{{74},{8}},{{202},{8}},{{42},{8}},{{170},{8}},{{106},{8}},{{234},{8}},
    {{26},{8}},{{154},{8}},{{90},{8}},{{218},{8}},{{58},{8}},{{186},{8}},{{122},{8}},{{250},{8}},
    {{6},{8}},{{134},{8}},{{70},{8}},{{198},{8}},{{38},{8}},{{166},{8}},{{102},{8}},{{230},{8}},
    {{22},{8}},{{150},{8}},{{86},{8}},{{214},{8}},{{54},{8}},{{182},{8}},{{118},{8}},{{246},{8}},
    {{14},{8}},{{142},{8}},{{78},{8}},{{206},{8}},{{46},{8}},{{174},{8}},{{110},{8}},{{238},{8}},
    {{30},{8}},{{158},{8}},{{94},{8}},{{222},{8}},{{62},{8}},{{190},{8}},{{126},{8}},{{254},{8}},
    {{1},{8}},{{129},{8}},{{65},{8}},{{193},{8}},{{33},{8}},{{161},{8}},{{97},{8}},{{225},{8}},
    {{17},{8}},{{145},{8}},{{81},{8}},{{209},{8}},{{49},{8}},{{177},{8}},{{113},{8}},{{241},{8}},
    {{9},{8}},{{137},{8}},{{73},{8}},{{201},{8}},{{41},{8}},{{169},{8}},{{105},{8}},{{233},{8}},
    {{25},{8}},{{153},{8}},{{89},{8}},{{217},{8}},{{57},{8}},{{185},{8}},{{121},{8}},{{249},{8}},
    {{5},{8}},{{133},{8}},{{69},{8}},{{197},{8}},{{37},{8}},{{165},{8}},{{101},{8}},{{229},{8}},
    {{21},{8}},{{149},{8}},{{85},{8}},{{213},{8}},{{53},{8}},{{181},{8}},{{117},{8}},{{245},{8}},
    {{13},{8}},{{141},{8}},{{77},{8}},{{205},{8}},{{45},{8}},{{173},{8}},{{109},{8}},{{237},{8}},
    {{29},{8}},{{157},{8}},{{93},{8}},{{221},{8}},{{61},{8}},{{189},{8}},{{125},{8}},{{253},{8}},
    {{19},{9}},{{275},{9}},{{147},{9}},{{403},{9}},{{83},{9}},{{339},{9}},{{211},{9}},{{467},{9}},
    {{51},{9}},{{307},{9}},{{179},{9}},{{435},{9}},{{115},{9}},{{371},{9}},{{243},{9}},{{499},{9}},
    {{11},{9}},{{267},{9}},{{139},{9}},{{395},{9}},{{75},{9}},{{331},{9}},{{203},{9}},{{459},{9}},
    {{43},{9}},{{299},{9}},{{171},{9}},{{427},{9}},{{107},{9}},{{363},{9}},{{235},{9}},{{491},{9}},
    {{27},{9}},{{283},{9}},{{155},{9}},{{411},{9}},{{91},{9}},{{347},{9}},{{219},{9}},{{475},{9}},
    {{59},{9}},{{315},{9}},{{187},{9}},{{443},{9}},{{123},{9}},{{379},{9}},{{251},{9}},{{507},{9}},
    {{7},{9}},{{263},{9}},{{135},{9}},{{391},{9}},{{71},{9}},{{327},{9}},{{199},{9}},{{455},{9}},
    {{39},{9}},{{295},{9}},{{167},{9}},{{423},{9}},{{103},{9}},{{359},{9}},{{231},{9}},{{487},{9}},
    {{23},{9}},{{279},{9}},{{151},{9}},{{407},{9}},{{87},{9}},{{343},{9}},{{215},{9}},{{471},{9}},
    {{55},{9}},{{311},{9}},{{183},{9}},{{439},{9}},{{119},{9}},{{375},{9}},{{247},{9}},{{503},{9}},
    {{15},{9}},{{271},{9}},{{143},{9}},{{399},{9}},{{79},{9}},{{335},{9}},{{207},{9}},{{463},{9}},
    {{47},{9}},{{303},{9}},{{175},{9}},{{431},{9}},{{111},{9}},{{367},{9}},{{239},{9}},{{495},{9}},
    {{31},{9}},{{287},{9}},{{159},{9}},{{415},{9}},{{95},{9}},{{351},{9}},{{223},{9}},{{479},{9}},
    {{63},{9}},{{319},{9}},{{191},{9}},{{447},{9}},{{127},{9}},{{383},{9}},{{255},{9}},{{511},{9}},
    {{0},{7}},{{64},{7}},{{32},{7}},{{96},{7}},{{16},{7}},{{80},{7}},{{48},{7}},{{112},{7}},
    {{8},{7}},{{72},{7}},{{40},{7}},{{104},{7}},{{24},{7}},{{88},{7}},{{56},{7}},{{120},{7}},
    {{4},{7}},{{68},{7}},{{36},{7}},{{100},{7}},{{20},{7}},{{84},{7}},{{52},{7}},{{116},{7}},
    {{3},{8}},{{131},{8}},{{67},{8}},{{195},{8}},{{35},{8}},{{163},{8}},{{99},{8}},{{227},{8}}
};
static const CtData static_dtree[30] = {
    {{0},{5}},{{16},{5}},{{8},{5}},{{24},{5}},{{4},{5}},{{20},{5}},{{12},{5}},{{28},{5}},
    {{2},{5}},{{18},{5}},{{10},{5}},{{26},{5}},{{6},{5}},{{22},{5}},{{14},{5}},{{30},{5}},
    {{1},{5}},{{17},{5}},{{9},{5}},{{25},{5}},{{5},{5}},{{21},{5}},{{13},{5}},{{29},{5}},
    {{3},{5}},{{19},{5}},{{11},{5}},{{27},{5}},{{7},{5}},{{23},{5}}
};

/* ------------------------------------------------------------------ checksums */
uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521; b %= 65521;
    }
    return (b << 16) | a;
}

/* ------------------------------------------------------------------ inflate */
typedef struct {
    const uint8_t *src; size_t len, pos;
    uint32_t bitbuf; int bitcnt;
    Buf out;
    int error;
} Inflater;

typedef struct { uint16_t count[16]; uint16_t symbol[320]; } Huff;

static int getbits(Inflater *s, int n) {
    while (s->bitcnt < n) {
        if (s->pos >= s->len) { s->error = 1; return 0; }
        s->bitbuf |= (uint32_t)s->src[s->pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    int v = (int)(s->bitbuf & ((1u << n) - 1));
    s->bitbuf >>= n; s->bitcnt -= n;
    return v;
}

static int huff_build(Huff *h, const uint8_t *lengths, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;
    return 0;
}

static int decode(Inflater *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= getbits(s, 1);
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count; first += count;
        first <<= 1; code <<= 1;
        if (s->error) return -1;
    }
    s->error = 1;
    return -1;
}

static const uint16_t len_base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const uint8_t len_extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const uint16_t dist_base[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const uint8_t dist_extra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

static void out_byte(Inflater *s, uint8_t b) {
    if (s->out.len == s->out.cap) buf_reserve(&s->out, 1);
    s->out.data[s->out.len++] = b;
}

static int codes(Inflater *s, const Huff *lit, const Huff *dist) {
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) { out_byte(s, (uint8_t)sym); continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        int len = len_base[sym] + getbits(s, len_extra[sym]);
        int ds = decode(s, dist);
        if (ds < 0 || ds >= 30) return -1;
        size_t d = dist_base[ds] + getbits(s, dist_extra[ds]);
        if (s->error || d > s->out.len) return -1;
        buf_reserve(&s->out, (size_t)len);
        uint8_t *o = s->out.data;
        size_t p = s->out.len;
        for (int i = 0; i < len; i++) o[p + i] = o[p + i - d];
        s->out.len += (size_t)len;
    }
}

uint8_t *inflate_raw(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len) {
    Inflater s;
    memset(&s, 0, sizeof s);
    s.src = src; s.len = src_len;
    buf_reserve(&s.out, expected ? expected : src_len * 4 + 64);
    Huff flit, fdist;           /* fixed codes, built on first use (per call: no shared mutable state) */
    int fixed_ready = 0;
    int last;
    do {
        last = getbits(&s, 1);
        int type = getbits(&s, 2);
        if (s.error) break;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.pos + 4 > s.len) { s.error = 1; break; }
            unsigned len = s.src[s.pos] | (s.src[s.pos + 1] << 8);
            s.pos += 4;
            if (s.pos + len > s.len) { s.error = 1; break; }
            buf_push(&s.out, s.src + s.pos, len);
            s.pos += len;
        } else if (type == 1) {
            if (!fixed_ready) {
                uint8_t l[288];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                huff_build(&flit, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                huff_build(&fdist, l, 30);
                fixed_ready = 1;
            }
            if (codes(&s, &flit, &fdist)) s.error = 1;
        } else if (type == 2) {
            static const uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
            uint8_t lengths[320];
            Huff lencode, lit, dist;
            int nlen = getbits(&s, 5) + 257, ndist = getbits(&s, 5) + 1, ncode = getbits(&s, 4) + 4;
            if (nlen > 286 || ndist > 30) { s.error = 1; break; }
            memset(lengths, 0, sizeof lengths);
            for (int i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)getbits(&s, 3);
            huff_build(&lencode, lengths, 19);
            int idx = 0;
            while (idx < nlen + ndist && !s.error) {
                int sym = decode(&s, &lencode);
                if (sym < 0) break;
                if (sym < 16) { lengths[idx++] = (uint8_t)sym; continue; }
                int rep, val = 0;
                if (sym == 16) {
                    if (idx == 0) { s.error = 1; break; }
                    val = lengths[idx - 1]; rep = 3 + getbits(&s, 2);
                } else if (sym == 17) rep = 3 + getbits(&s, 3);
                else rep = 11 + getbits(&s, 7);
                if (idx + rep > nlen + ndist) { s.error = 1; break; }
                while (rep--) lengths[idx++] = (uint8_t)val;
            }
            if (s.error) break;
            huff_build(&lit, lengths, nlen);
            huff_build(&dist, lengths + nlen, ndist);
            if (codes(&s, &lit, &dist)) s.error = 1;
        } else {
            s.error = 1;
        }
    } while (!last && !s.error);
    if (s.error) { buf_free(&s.out); return NULL; }
    buf_reserve(&s.out, 1);
    s.out.data[s.out.len] = 0;
    *out_len = s.out.len;
    return s.out.data;
}

uint8_t *zlib_decompress(const uint8_t *src, size_t len, size_t *out_len) {
    if (len < 6 || (src[0] & 0x0F) != 8) return NULL;
    return inflate_raw(src + 2, len - 2, 0, out_len);
}

uint8_t *gzip_decompress(const uint8_t *src, size_t len, size_t *out_len) {
    if (len < 18 || src[0] != 0x1F || src[1] != 0x8B) return NULL;
    uint8_t flg = src[3];
    size_t p = 10;
    if (flg & 4) { if (p + 2 > len) return NULL; p += 2 + (src[p] | (src[p + 1] << 8)); }
    if (flg & 8) { while (p < len && src[p]) p++; p++; }
    if (flg & 16) { while (p < len && src[p]) p++; p++; }
    if (flg & 2) p += 2;
    if (p >= len) return NULL;
    size_t isize = src[len - 4] | (src[len - 3] << 8) | (src[len - 2] << 16) | ((size_t)src[len - 1] << 24);
    return inflate_raw(src + p, len - p, isize, out_len);
}

/* ------------------------------------------------------------------ deflate (zlib 1.2.8 deflate.c + trees.c) */
enum {
    MAX_BITS = 15, MAX_BL_BITS = 7, END_BLOCK = 256, REP_3_6 = 16, REPZ_3_10 = 17, REPZ_11_138 = 18,
    LENGTH_CODES = 29, LITERALS = 256, L_CODES = LITERALS + 1 + LENGTH_CODES, D_CODES = 30, BL_CODES = 19,
    HEAP_SIZE = 2 * L_CODES + 1, SMALLEST = 1,
    MIN_MATCH = 3, MAX_MATCH = 258, MIN_LOOKAHEAD = MAX_MATCH + MIN_MATCH + 1, NIL = 0,
    W_BITS = 15, W_SIZE = 1 << W_BITS, W_MASK = W_SIZE - 1, MAX_DIST = W_SIZE - MIN_LOOKAHEAD,
    MEM_LEVEL = 8, HASH_BITS = MEM_LEVEL + 7, HASH_SIZE = 1 << HASH_BITS, HASH_MASK = HASH_SIZE - 1,
    HASH_SHIFT = (HASH_BITS + MIN_MATCH - 1) / MIN_MATCH, LIT_BUFSIZE = 1 << (MEM_LEVEL + 6),
    GOOD_LENGTH = 8, MAX_LAZY = 16, NICE_LENGTH = 128, MAX_CHAIN = 128,   /* configuration_table[6] */
    TOO_FAR = 4096, STORED_BLOCK = 0, STATIC_TREES = 1, DYN_TREES = 2
};

static const uint8_t extra_blbits[BL_CODES] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,3,7};
static const uint8_t bl_order[BL_CODES] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

typedef struct { const CtData *static_tree; const uint8_t *extra_bits; int extra_base, elems, max_length; } StaticTreeDesc;
typedef struct { CtData *dyn_tree; int max_code; const StaticTreeDesc *stat_desc; } TreeDesc;

static const StaticTreeDesc static_l_desc = {static_ltree, len_extra, LITERALS + 1, L_CODES, MAX_BITS};
static const StaticTreeDesc static_d_desc = {static_dtree, dist_extra, 0, D_CODES, MAX_BITS};
static const StaticTreeDesc static_bl_desc = {NULL, extra_blbits, 0, BL_CODES, MAX_BL_BITS};

#define d_code(dist) ((dist) < 256 ? dist_code_tab[dist] : dist_code_tab[256 + ((dist) >> 7)])

typedef struct {                        /* deflate_state, the fields level 6 uses */
    const uint8_t *next_in; size_t avail_in;
    uint8_t *window;                    /* 2 * W_SIZE */
    uint16_t *prev, *head;
    unsigned ins_h, strstart, match_start, lookahead, prev_length, match_length, prev_match, match_available, insert;
    long block_start;
    CtData dyn_ltree[HEAP_SIZE], dyn_dtree[2 * D_CODES + 1], bl_tree[2 * BL_CODES + 1];
    TreeDesc l_desc, d_desc, bl_desc;
    uint16_t bl_count[MAX_BITS + 1];
    int heap[2 * L_CODES + 1], heap_len, heap_max;
    uint8_t depth[2 * L_CODES + 1];
    uint8_t *l_buf; uint16_t *d_buf;
    unsigned last_lit;
    unsigned long opt_len, static_len;
    Buf out;                            /* pending output */
    uint64_t bi_buf; int bi_valid;      /* bit buffer (LSB first; same bytes as zlib's 16-bit bi_buf) */
} Deflate;

/* ---- bit output (trees.c send_bits / bi_windup / put_short) */
static void send_bits(Deflate *s, unsigned value, int length) {
    s->bi_buf |= (uint64_t)value << s->bi_valid;
    s->bi_valid += length;
    if (s->bi_valid >= 32) {
        if (s->out.len + 4 > s->out.cap) buf_reserve(&s->out, 4);
        uint8_t *o = s->out.data + s->out.len;
        o[0] = (uint8_t)s->bi_buf; o[1] = (uint8_t)(s->bi_buf >> 8);
        o[2] = (uint8_t)(s->bi_buf >> 16); o[3] = (uint8_t)(s->bi_buf >> 24);
        s->out.len += 4;
        s->bi_buf >>= 32; s->bi_valid -= 32;
    }
}
#define send_code(s, c, tree) send_bits(s, (tree)[c].fc.code, (tree)[c].dl.len)

static void bi_windup(Deflate *s) {
    while (s->bi_valid > 0) {
        uint8_t b = (uint8_t)s->bi_buf;
        buf_push(&s->out, &b, 1);
        s->bi_buf >>= 8; s->bi_valid -= 8;
    }
    s->bi_buf = 0; s->bi_valid = 0;
}

/* ---- trees.c */
static void init_block(Deflate *s) {
    for (int n = 0; n < L_CODES; n++) s->dyn_ltree[n].fc.freq = 0;
    for (int n = 0; n < D_CODES; n++) s->dyn_dtree[n].fc.freq = 0;
    for (int n = 0; n < BL_CODES; n++) s->bl_tree[n].fc.freq = 0;
    s->dyn_ltree[END_BLOCK].fc.freq = 1;
    s->opt_len = s->static_len = 0;
    s->last_lit = 0;
}

#define smaller(tree, n, m, depth) \
    ((tree)[n].fc.freq < (tree)[m].fc.freq || ((tree)[n].fc.freq == (tree)[m].fc.freq && (depth)[n] <= (depth)[m]))

static void pqdownheap(Deflate *s, const CtData *tree, int k) {
    int v = s->heap[k];
    int j = k << 1;
    while (j <= s->heap_len) {
        if (j < s->heap_len && smaller(tree, s->heap[j + 1], s->heap[j], s->depth)) j++;
        if (smaller(tree, v, s->heap[j], s->depth)) break;
        s->heap[k] = s->heap[j]; k = j;
        j <<= 1;
    }
    s->heap[k] = v;
}

static void gen_bitlen(Deflate *s, TreeDesc *desc) {
    CtData *tree = desc->dyn_tree;
    int max_code = desc->max_code;
    const CtData *stree = desc->stat_desc->static_tree;
    const uint8_t *extra = desc->stat_desc->extra_bits;
    int base = desc->stat_desc->extra_base, max_length = desc->stat_desc->max_length;
    int h, n, m, bits, xbits, overflow = 0;
    for (bits = 0; bits <= MAX_BITS; bits++) s->bl_count[bits] = 0;
    tree[s->heap[s->heap_max]].dl.len = 0;          /* root of the heap */
    for (h = s->heap_max + 1; h < HEAP_SIZE; h++) {
        n = s->heap[h];
        bits = tree[tree[n].dl.dad].dl.len + 1;
        if (bits > max_length) bits = max_length, overflow++;
        tree[n].dl.len = (uint16_t)bits;
        if (n > max_code) continue;                 /* not a leaf node */
        s->bl_count[bits]++;
        xbits = 0;
        if (n >= base) xbits = extra[n - base];
        unsigned f = tree[n].fc.freq;
        s->opt_len += (unsigned long)f * (unsigned long)(bits + xbits);
        if (stree) s->static_len += (unsigned long)f * (unsigned long)(stree[n].dl.len + xbits);
    }
    if (overflow == 0) return;
    do {                                            /* find the first bit length which could increase */
        bits = max_length - 1;
        while (s->bl_count[bits] == 0) bits--;
        s->bl_count[bits]--;
        s->bl_count[bits + 1] += 2;
        s->bl_count[max_length]--;
        overflow -= 2;
    } while (overflow > 0);
    for (bits = max_length; bits != 0; bits--) {    /* recompute all bit lengths in increasing frequency */
        n = s->bl_count[bits];
        while (n != 0) {
            m = s->heap[--h];
            if (m > max_code) continue;
            if ((unsigned)tree[m].dl.len != (unsigned)bits) {
                s->opt_len += ((unsigned long)bits - tree[m].dl.len) * tree[m].fc.freq;
                tree[m].dl.len = (uint16_t)bits;
            }
            n--;
        }
    }
}

static unsigned bi_reverse(unsigned code, int len) {
    unsigned res = 0;
    do { res |= code & 1; code >>= 1; res <<= 1; } while (--len > 0);
    return res >> 1;
}

static void gen_codes(CtData *tree, int max_code, const uint16_t *bl_count) {
    uint16_t next_code[MAX_BITS + 1];
    unsigned code = 0;
    for (int bits = 1; bits <= MAX_BITS; bits++) {
        code = (code + bl_count[bits - 1]) << 1;
        next_code[bits] = (uint16_t)code;
    }
    for (int n = 0; n <= max_code; n++) {
        int len = tree[n].dl.len;
        if (len == 0) continue;
        tree[n].fc.code = (uint16_t)bi_reverse(next_code[len]++, len);
    }
}

static void build_tree(Deflate *s, TreeDesc *desc) {
    CtData *tree = desc->dyn_tree;
    const CtData *stree = desc->stat_desc->static_tree;
    int elems = desc->stat_desc->elems;
    int n, m, max_code = -1, node;
    s->heap_len = 0; s->heap_max = HEAP_SIZE;
    for (n = 0; n < elems; n++) {
        if (tree[n].fc.freq != 0) {
            s->heap[++(s->heap_len)] = max_code = n;
            s->depth[n] = 0;
        } else {
            tree[n].dl.len = 0;
        }
    }
    /* The pkzip format requires that at least one distance code exists, and that at least one bit should be sent
     * even if there is only one possible code: force at least two codes of non zero frequency. */
    while (s->heap_len < 2) {
        node = s->heap[++(s->heap_len)] = (max_code < 2 ? ++max_code : 0);
        tree[node].fc.freq = 1;
        s->depth[node] = 0;
        s->opt_len--;
        if (stree) s->static_len -= stree[node].dl.len;
    }
    desc->max_code = max_code;
    for (n = s->heap_len / 2; n >= 1; n--) pqdownheap(s, tree, n);
    node = elems;
    do {
        n = s->heap[SMALLEST];                      /* pqremove */
        s->heap[SMALLEST] = s->heap[s->heap_len--];
        pqdownheap(s, tree, SMALLEST);
        m = s->heap[SMALLEST];
        s->heap[--(s->heap_max)] = n;
        s->heap[--(s->heap_max)] = m;
        tree[node].fc.freq = (uint16_t)(tree[n].fc.freq + tree[m].fc.freq);
        s->depth[node] = (uint8_t)((s->depth[n] >= s->depth[m] ? s->depth[n] : s->depth[m]) + 1);
        tree[n].dl.dad = tree[m].dl.dad = (uint16_t)node;
        s->heap[SMALLEST] = node++;
        pqdownheap(s, tree, SMALLEST);
    } while (s->heap_len >= 2);
    s->heap[--(s->heap_max)] = s->heap[SMALLEST];
    gen_bitlen(s, desc);
    gen_codes(tree, max_code, s->bl_count);
}

static void scan_tree(Deflate *s, CtData *tree, int max_code) {
    int prevlen = -1, curlen, nextlen = tree[0].dl.len, count = 0, max_count = 7, min_count = 4;
    if (nextlen == 0) max_count = 138, min_count = 3;
    tree[max_code + 1].dl.len = (uint16_t)0xffff;  /* guard */
    for (int n = 0; n <= max_code; n++) {
        curlen = nextlen; nextlen = tree[n + 1].dl.len;
        if (++count < max_count && curlen == nextlen) {
            continue;
        } else if (count < min_count) {
            s->bl_tree[curlen].fc.freq = (uint16_t)(s->bl_tree[curlen].fc.freq + count);
        } else if (curlen != 0) {
            if (curlen != prevlen) s->bl_tree[curlen].fc.freq++;
            s->bl_tree[REP_3_6].fc.freq++;
        } else if (count <= 10) {
            s->bl_tree[REPZ_3_10].fc.freq++;
        } else {
            s->bl_tree[REPZ_11_138].fc.freq++;
        }
        count = 0; prevlen = curlen;
        if (nextlen == 0) max_count = 138, min_count = 3;
        else if (curlen == nextlen) max_count = 6, min_count = 3;
        else max_count = 7, min_count = 4;
    }
}

static void send_tree(Deflate *s, const CtData *tree, int max_code) {
    int prevlen = -1, curlen, nextlen = tree[0].dl.len, count = 0, max_count = 7, min_count = 4;
    if (nextlen == 0) max_count = 138, min_count = 3;
    for (int n = 0; n <= max_code; n++) {           /* guard already set by scan_tree */
        curlen = nextlen; nextlen = tree[n + 1].dl.len;
        if (++count < max_count && curlen == nextlen) {
            continue;
        } else if (count < min_count) {
            do { send_code(s, curlen, s->bl_tree); } while (--count != 0);
        } else if (curlen != 0) {
            if (curlen != prevlen) { send_code(s, curlen, s->bl_tree); count--; }
            send_code(s, REP_3_6, s->bl_tree); send_bits(s, (unsigned)(count - 3), 2);
        } else if (count <= 10) {
            send_code(s, REPZ_3_10, s->bl_tree); send_bits(s, (unsigned)(count - 3), 3);
        } else {
            send_code(s, REPZ_11_138, s->bl_tree); send_bits(s, (unsigned)(count - 11), 7);
        }
        count = 0; prevlen = curlen;
        if (nextlen == 0) max_count = 138, min_count = 3;
        else if (curlen == nextlen) max_count = 6, min_count = 3;
        else max_count = 7, min_count = 4;
    }
}

static int build_bl_tree(Deflate *s) {
    int max_blindex;
    scan_tree(s, s->dyn_ltree, s->l_desc.max_code);
    scan_tree(s, s->dyn_dtree, s->d_desc.max_code);
    build_tree(s, &s->bl_desc);
    for (max_blindex = BL_CODES - 1; max_blindex >= 3; max_blindex--)
        if (s->bl_tree[bl_order[max_blindex]].dl.len != 0) break;
    s->opt_len += 3 * ((unsigned long)max_blindex + 1) + 5 + 5 + 4;
    return max_blindex;
}

static void send_all_trees(Deflate *s, int lcodes, int dcodes, int blcodes) {
    send_bits(s, (unsigned)(lcodes - 257), 5);
    send_bits(s, (unsigned)(dcodes - 1), 5);
    send_bits(s, (unsigned)(blcodes - 4), 4);
    for (int rank = 0; rank < blcodes; rank++) send_bits(s, s->bl_tree[bl_order[rank]].dl.len, 3);
    send_tree(s, s->dyn_ltree, lcodes - 1);
    send_tree(s, s->dyn_dtree, dcodes - 1);
}

static void compress_block(Deflate *s, const CtData *ltree, const CtData *dtree) {
    unsigned lx = 0;
    if (s->last_lit != 0) do {
        unsigned dist = s->d_buf[lx];
        int lc = s->l_buf[lx++];
        if (dist == 0) {
            send_code(s, lc, ltree);
        } else {
            unsigned code = length_code_tab[lc];
            send_code(s, code + LITERALS + 1, ltree);
            int extra = len_extra[code];
            if (extra != 0) send_bits(s, (unsigned)(lc - base_length[code]), extra);
            dist--;
            code = d_code(dist);
            send_code(s, code, dtree);
            extra = dist_extra[code];
            if (extra != 0) send_bits(s, dist - (unsigned)base_dist[code], extra);
        }
    } while (lx < s->last_lit);
    send_code(s, END_BLOCK, ltree);
}

static void tr_stored_block(Deflate *s, const uint8_t *buf, unsigned long stored_len, int last) {
    send_bits(s, (STORED_BLOCK << 1) + (unsigned)last, 3);
    bi_windup(s);
    uint8_t hdr[4] = {(uint8_t)stored_len, (uint8_t)(stored_len >> 8), (uint8_t)~stored_len, (uint8_t)(~stored_len >> 8)};
    buf_push(&s->out, hdr, 4);
    buf_push(&s->out, buf, (size_t)stored_len);
}

/* trees.c _tr_flush_block: stored, static or dynamic, whichever is smallest (static on a tie with dynamic) */
static void tr_flush_block(Deflate *s, const uint8_t *buf, unsigned long stored_len, int last) {
    unsigned long opt_lenb, static_lenb;
    build_tree(s, &s->l_desc);
    build_tree(s, &s->d_desc);
    int max_blindex = build_bl_tree(s);
    opt_lenb = (s->opt_len + 3 + 7) >> 3;
    static_lenb = (s->static_len + 3 + 7) >> 3;
    if (static_lenb <= opt_lenb) opt_lenb = static_lenb;
    if (stored_len + 4 <= opt_lenb && buf != NULL) {
        tr_stored_block(s, buf, stored_len, last);
    } else if (static_lenb == opt_lenb) {
        send_bits(s, (STATIC_TREES << 1) + (unsigned)last, 3);
        compress_block(s, static_ltree, static_dtree);
    } else {
        send_bits(s, (DYN_TREES << 1) + (unsigned)last, 3);
        send_all_trees(s, s->l_desc.max_code + 1, s->d_desc.max_code + 1, max_blindex + 1);
        compress_block(s, s->dyn_ltree, s->dyn_dtree);
    }
    init_block(s);
    if (last) bi_windup(s);
}

/* ---- deflate.c */
#define UPDATE_HASH(h, c) ((h) = (((h) << HASH_SHIFT) ^ (c)) & HASH_MASK)
#define INSERT_STRING(s, str, match_head) \
    (UPDATE_HASH((s)->ins_h, (s)->window[(str) + (MIN_MATCH - 1)]), \
     (match_head) = (s)->prev[(str) & W_MASK] = (s)->head[(s)->ins_h], \
     (s)->head[(s)->ins_h] = (uint16_t)(str))

static void fill_window(Deflate *s) {
    unsigned n, more;
    do {
        more = 2u * W_SIZE - s->lookahead - s->strstart;
        if (s->strstart >= W_SIZE + MAX_DIST) {     /* slide the upper half of the window down */
            memcpy(s->window, s->window + W_SIZE, W_SIZE);
            s->match_start -= W_SIZE;
            s->strstart -= W_SIZE;
            s->block_start -= (long)W_SIZE;
            for (n = 0; n < HASH_SIZE; n++) { unsigned m = s->head[n]; s->head[n] = (uint16_t)(m >= W_SIZE ? m - W_SIZE : NIL); }
            for (n = 0; n < W_SIZE; n++) { unsigned m = s->prev[n]; s->prev[n] = (uint16_t)(m >= W_SIZE ? m - W_SIZE : NIL); }
            more += W_SIZE;
        }
        if (s->avail_in == 0) break;
        n = s->avail_in < more ? (unsigned)s->avail_in : more;     /* read_buf */
        memcpy(s->window + s->strstart + s->lookahead, s->next_in, n);
        s->next_in += n; s->avail_in -= n;
        s->lookahead += n;
        if (s->lookahead + s->insert >= MIN_MATCH) {  /* initialize the hash value now that we have some input */
            unsigned str = s->strstart - s->insert;
            s->ins_h = s->window[str];
            UPDATE_HASH(s->ins_h, s->window[str + 1]);
            while (s->insert) {
                UPDATE_HASH(s->ins_h, s->window[str + MIN_MATCH - 1]);
                s->prev[str & W_MASK] = s->head[s->ins_h];
                s->head[s->ins_h] = (uint16_t)str;
                str++;
                s->insert--;
                if (s->lookahead + s->insert < MIN_MATCH) break;
            }
        }
    } while (s->lookahead < MIN_LOOKAHEAD && s->avail_in != 0);
    /* zlib zeroes the WIN_INIT bytes past the data that were never written (high_water); the window here is
     * calloc'd, which leaves exactly those bytes zero, so longest_match sees the same bytes past the end */
}

static unsigned longest_match(Deflate *s, unsigned cur_match) {
    unsigned chain_length = MAX_CHAIN;
    const uint8_t *window = s->window;
    const uint8_t *scan = window + s->strstart, *match;
    int len, best_len = (int)s->prev_length, nice_match = NICE_LENGTH;
    unsigned limit = s->strstart > (unsigned)MAX_DIST ? s->strstart - (unsigned)MAX_DIST : NIL;
    const uint16_t *prev = s->prev;
    const uint8_t *strend = window + s->strstart + MAX_MATCH;
    uint8_t scan_end1 = scan[best_len - 1], scan_end = scan[best_len];
    if (s->prev_length >= GOOD_LENGTH) chain_length >>= 2;
    if ((unsigned)nice_match > s->lookahead) nice_match = (int)s->lookahead;
    do {
        match = window + cur_match;
        if (match[best_len] != scan_end || match[best_len - 1] != scan_end1 || *match != *scan || *++match != scan[1])
            continue;
        scan += 2, match++;
        do {
        } while (*++scan == *++match && *++scan == *++match && *++scan == *++match && *++scan == *++match &&
                 *++scan == *++match && *++scan == *++match && *++scan == *++match && *++scan == *++match &&
                 scan < strend);
        len = MAX_MATCH - (int)(strend - scan);
        scan = strend - MAX_MATCH;
        if (len > best_len) {
            s->match_start = cur_match;
            best_len = len;
            if (len >= nice_match) break;
            scan_end1 = scan[best_len - 1];
            scan_end = scan[best_len];
        }
    } while ((cur_match = prev[cur_match & W_MASK]) > limit && --chain_length != 0);
    if ((unsigned)best_len <= s->lookahead) return (unsigned)best_len;
    return s->lookahead;
}

static void flush_block(Deflate *s, int last) {   /* FLUSH_BLOCK_ONLY */
    tr_flush_block(s, s->block_start >= 0L ? s->window + (unsigned)s->block_start : NULL,
                   (unsigned long)((long)s->strstart - s->block_start), last);
    s->block_start = (long)s->strstart;
}

/* _tr_tally: returns 1 when the symbol buffer is full (last_lit == lit_bufsize - 1) */
static int tr_tally(Deflate *s, unsigned dist, unsigned lc) {
    s->d_buf[s->last_lit] = (uint16_t)dist;
    s->l_buf[s->last_lit++] = (uint8_t)lc;
    if (dist == 0) {
        s->dyn_ltree[lc].fc.freq++;
    } else {
        dist--;
        s->dyn_ltree[length_code_tab[lc] + LITERALS + 1].fc.freq++;
        s->dyn_dtree[d_code(dist)].fc.freq++;
    }
    return s->last_lit == LIT_BUFSIZE - 1;
}

/* deflate_slow (levels 4..9, lazy match evaluation). finish = 0 is Z_NO_FLUSH (returns when the input runs out,
 * i.e. need_more), 1 is Z_FINISH. */
static void deflate_slow(Deflate *s, int finish) {
    unsigned hash_head;
    int bflush;
    for (;;) {
        if (s->lookahead < MIN_LOOKAHEAD) {
            fill_window(s);
            if (s->lookahead < MIN_LOOKAHEAD && !finish) return;
            if (s->lookahead == 0) break;
        }
        hash_head = NIL;
        if (s->lookahead >= MIN_MATCH) INSERT_STRING(s, s->strstart, hash_head);
        s->prev_length = s->match_length, s->prev_match = s->match_start;
        s->match_length = MIN_MATCH - 1;
        if (hash_head != NIL && s->prev_length < MAX_LAZY && s->strstart - hash_head <= MAX_DIST) {
            s->match_length = longest_match(s, hash_head);
            if (s->match_length <= 5 && s->match_length == MIN_MATCH && s->strstart - s->match_start > TOO_FAR)
                s->match_length = MIN_MATCH - 1;
        }
        if (s->prev_length >= MIN_MATCH && s->match_length <= s->prev_length) {
            unsigned max_insert = s->strstart + s->lookahead - MIN_MATCH;
            bflush = tr_tally(s, s->strstart - 1 - s->prev_match, s->prev_length - MIN_MATCH);
            s->lookahead -= s->prev_length - 1;
            s->prev_length -= 2;
            do {
                if (++s->strstart <= max_insert) INSERT_STRING(s, s->strstart, hash_head);
            } while (--s->prev_length != 0);
            s->match_available = 0;
            s->match_length = MIN_MATCH - 1;
            s->strstart++;
            if (bflush) flush_block(s, 0);
        } else if (s->match_available) {
            bflush = tr_tally(s, 0, s->window[s->strstart - 1]);
            if (bflush) flush_block(s, 0);
            s->strstart++;
            s->lookahead--;
        } else {
            s->match_available = 1;
            s->strstart++;
            s->lookahead--;
        }
    }
    if (s->match_available) {
        tr_tally(s, 0, s->window[s->strstart - 1]);
        s->match_available = 0;
    }
    s->insert = s->strstart < MIN_MATCH - 1 ? s->strstart : MIN_MATCH - 1;
    flush_block(s, 1);
}

/* Raw DEFLATE of src appended to *out, as Java's Deflater(DEFAULT_COMPRESSION) writes it. piece > 0 feeds the input
 * in pieces of that size with Z_NO_FLUSH before Z_FINISH, as DeflaterOutputStream does (same output). */
static void deflate_java(Buf *out, const uint8_t *src, size_t len, size_t piece) {
    Deflate *s = xcalloc(1, sizeof *s);
    s->window = xcalloc(2 * W_SIZE, 1);
    s->prev = xcalloc(W_SIZE, sizeof(uint16_t));
    s->head = xcalloc(HASH_SIZE, sizeof(uint16_t));
    s->l_buf = xmalloc(LIT_BUFSIZE);
    s->d_buf = xmalloc(LIT_BUFSIZE * sizeof(uint16_t));
    s->out = *out;
    buf_reserve(&s->out, len / 2 + 64);
    s->l_desc.dyn_tree = s->dyn_ltree; s->l_desc.stat_desc = &static_l_desc;
    s->d_desc.dyn_tree = s->dyn_dtree; s->d_desc.stat_desc = &static_d_desc;
    s->bl_desc.dyn_tree = s->bl_tree; s->bl_desc.stat_desc = &static_bl_desc;
    init_block(s);
    s->match_length = s->prev_length = MIN_MATCH - 1;   /* lm_init */
    if (piece) {
        for (size_t off = 0; off < len; off += piece) {
            s->next_in = src + off;
            s->avail_in = len - off < piece ? len - off : piece;
            deflate_slow(s, 0);
        }
    } else {
        s->next_in = src; s->avail_in = len;
    }
    deflate_slow(s, 1);
    *out = s->out;
    free(s->window); free(s->prev); free(s->head); free(s->l_buf); free(s->d_buf); free(s);
}

/* DeflaterOutputStream: zlib header 78 9C (deflate.c: CM 8, CINFO 7, FLEVEL 2 for level 6), adler32 big-endian */
uint8_t *zlib_compress(const uint8_t *src, size_t len, size_t *out_len) {
    Buf out = {0};
    uint8_t hdr[2] = {0x78, 0x9C};
    buf_push(&out, hdr, 2);
    deflate_java(&out, src, len, 0);
    uint32_t a = adler32(src, len);
    uint8_t tail[4] = {(uint8_t)(a >> 24), (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a};
    buf_push(&out, tail, 4);
    *out_len = out.len;
    return out.data;
}

uint8_t *gzip_compress(const uint8_t *src, size_t len, size_t *out_len) {
    Buf out = {0};
    uint8_t hdr[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0};   /* java.util.zip.GZIPOutputStream: no mtime, XFL 0, OS 0 */
    buf_push(&out, hdr, 10);
    deflate_java(&out, src, len, 0);
    uint32_t c = crc32_update(0, src, len);
    uint8_t tail[8] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24),
                       (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16), (uint8_t)(len >> 24)};
    buf_push(&out, tail, 8);
    *out_len = out.len;
    return out.data;
}
