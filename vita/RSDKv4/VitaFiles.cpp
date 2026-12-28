// Player files: unpacking Scripts.zip (text mods need it) and finding a data pack with a different name
#if defined(__vita__) || defined(VITAFILES_TEST)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <zlib.h>
#include <string>
#include <vector>

static std::string lower(std::string s)
{
    for (char &c : s) c = tolower((unsigned char)c);
    return s;
}
static unsigned le(const unsigned char *p, int n)
{
    unsigned v = 0;
    while (n--) v = v << 8 | p[n];
    return v;
}
static void makeParents(const std::string &path, size_t from)
{
    for (size_t p = path.find('/', from); p != std::string::npos; p = path.find('/', p + 1)) mkdir(path.substr(0, p).c_str(), 0777);
}

// Extracts the .txt files of base/Scripts.zip into base/Scripts/, once per zip. Returns the number written, or -1 if it's damaged
int UnpackScripts(const std::string &base)
{
    FILE *zip = fopen((base + "Scripts.zip").c_str(), "rb");
    if (!zip) return 0;
    fseek(zip, 0, SEEK_END);
    long size = ftell(zip);

    // the end record is within the last 64K; it points at the list of files
    std::vector<unsigned char> tail(size < 65557 ? size : 65557);
    fseek(zip, size - (long)tail.size(), SEEK_SET);
    long end = -1;
    if (fread(tail.data(), 1, tail.size(), zip) == tail.size())
        for (long i = (long)tail.size() - 22; i >= 0 && end < 0; --i)
            if (le(&tail[i], 4) == 0x06054b50) end = i;
    if (end < 0) { fclose(zip); return -1; }
    unsigned count = le(&tail[end + 10], 2), dirSize = le(&tail[end + 12], 4), dirAt = le(&tail[end + 16], 4);
    if (dirAt + (unsigned long)dirSize > (unsigned long)size) { fclose(zip); return -1; }
    std::vector<unsigned char> dir(dirSize);
    fseek(zip, dirAt, SEEK_SET);
    if (fread(dir.data(), 1, dirSize, zip) != dirSize) { fclose(zip); return -1; }

    // skip if this exact zip was already unpacked
    unsigned long stamp = crc32(crc32(0, NULL, 0), dir.data(), dirSize);
    std::string out = base + "Scripts/", mark = out + ".unpacked";
    unsigned long done = 0;
    if (FILE *m = fopen(mark.c_str(), "r")) {
        if (fscanf(m, "%lu", &done) != 1) done = 0;
        fclose(m);
    }
    if (done == stamp) { fclose(zip); return 0; }

    mkdir((base + "Scripts").c_str(), 0777);
    int written = 0;
    bool failed = false;
    size_t p    = 0;
    for (unsigned i = 0; i < count && p + 46 <= dir.size() && le(&dir[p], 4) == 0x02014b50; ++i) {
        unsigned method = le(&dir[p + 10], 2), packed = le(&dir[p + 20], 4), full = le(&dir[p + 24], 4);
        unsigned nameLen = le(&dir[p + 28], 2), extra = le(&dir[p + 30], 2), comment = le(&dir[p + 32], 2), at = le(&dir[p + 42], 4);
        if (p + 46 + nameLen > dir.size()) break;
        std::string name((const char *)&dir[p + 46], nameLen);
        p += 46 + nameLen + extra + comment;

        for (char &c : name)
            if (c == '\\') c = '/';
        // the zip may or may not have the Scripts folder itself in it
        std::string l = lower(name);
        size_t s      = l.rfind("scripts/");
        if (s != std::string::npos && (!s || name[s - 1] == '/')) name = name.substr(s + 8);
        // only text scripts, and never outside the Scripts folder
        if (name.size() < 5 || lower(name.substr(name.size() - 4)) != ".txt" || name[0] == '/' || name.find("..") != std::string::npos
            || name.find(':') != std::string::npos || full > 0x200000 || packed > 0x200000)
            continue;

        unsigned char head[30];
        fseek(zip, at, SEEK_SET);
        if (fread(head, 1, 30, zip) != 30 || le(head, 4) != 0x04034b50) { failed = true; continue; }
        fseek(zip, le(head + 26, 2) + le(head + 28, 2), SEEK_CUR);
        std::vector<unsigned char> in(packed + 1), data(full + 1);
        if (fread(in.data(), 1, packed, zip) != packed) { failed = true; continue; }
        if (method == 0 && packed == full)
            memcpy(data.data(), in.data(), full);
        else if (method == 8) {
            z_stream z = {};
            z.next_in = in.data(); z.avail_in = packed;
            z.next_out = data.data(); z.avail_out = full + 1;
            bool ok = inflateInit2(&z, -MAX_WBITS) == Z_OK && inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == full;
            inflateEnd(&z);
            if (!ok) { failed = true; continue; }
        }
        else { failed = true; continue; }

        std::string path = out + name;
        makeParents(path, out.size());
        FILE *f = fopen(path.c_str(), "wb");
        if (!f) { failed = true; continue; }
        if (fwrite(data.data(), 1, full, f) == full) ++written;
        else failed = true;
        fclose(f);
    }
    fclose(zip);
    if (!failed)
        if (FILE *m = fopen(mark.c_str(), "w")) { fprintf(m, "%lu\n", stamp); fclose(m); }
    return failed ? -1 : written;
}

static bool isDataPack(const std::string &path)
{
    char magic[6];
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    bool ok = fread(magic, 1, 6, f) == 6 && !memcmp(magic, "RSDKvB", 6);
    fclose(f);
    return ok;
}

// "Data.rsdk" first, then "Data*.rsdk" names, preferring ones with a 2. Names marked 1 (Sonic 1) are left alone
std::string FindDataPack(const std::string &base)
{
    if (isDataPack(base + "Data.rsdk")) return "Data.rsdk";
    std::string best;
    int bestScore = 0;
    DIR *d        = opendir(base.c_str());
    if (!d) return best;
    while (dirent *e = readdir(d)) {
        std::string name = e->d_name, l = lower(name);
        if (l.size() < 9 || l.compare(0, 4, "data") || l.compare(l.size() - 5, 5, ".rsdk")) continue;
        std::string middle = l.substr(4, l.size() - 9);
        int score          = middle.find('2') != std::string::npos ? 2 : middle.find('1') != std::string::npos ? 0 : 1;
        if (score && (score > bestScore || (score == bestScore && name < best)) && isDataPack(base + name)) {
            best      = name;
            bestScore = score;
        }
    }
    closedir(d);
    return best;
}
#endif
