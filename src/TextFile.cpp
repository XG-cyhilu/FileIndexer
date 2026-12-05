#include "TextFile.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <vector>

namespace textfile {
namespace {

std::wstring DecodeUtf16(const char* p, size_t bytes, bool bigEndian) {
    size_t n = bytes / 2;
    std::wstring out(n, L'\0');
    const unsigned char* u = (const unsigned char*)p;
    for (size_t i = 0; i < n; ++i) {
        unsigned lo = u[i * 2], hi = u[i * 2 + 1];
        out[i] = (wchar_t)(bigEndian ? ((lo << 8) | hi) : ((hi << 8) | lo));
    }
    return out;
}

std::wstring MultiByteToWide(const char* p, size_t bytes, UINT cp, DWORD flags) {
    if (bytes == 0) return {};
    int need = MultiByteToWideChar(cp, flags, p, (int)bytes, nullptr, 0);
    if (need <= 0) return {};
    std::wstring out((size_t)need, L'\0');
    MultiByteToWideChar(cp, flags, p, (int)bytes, out.data(), need);
    return out;
}

std::wstring Decode(const std::vector<char>& buf) {
    const unsigned char* u = (const unsigned char*)buf.data();
    size_t n = buf.size();
    if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
        return MultiByteToWide(buf.data() + 3, n - 3, CP_UTF8, 0);
    }
    if (n >= 2 && u[0] == 0xFF && u[1] == 0xFE) {
        return DecodeUtf16(buf.data() + 2, n - 2, false);
    }
    if (n >= 2 && u[0] == 0xFE && u[1] == 0xFF) {
        return DecodeUtf16(buf.data() + 2, n - 2, true);
    }
    // 没有 BOM：先按严格 UTF-8 试，失败退回系统 ANSI（中文环境即 GBK）
    std::wstring w = MultiByteToWide(buf.data(), n, CP_UTF8, MB_ERR_INVALID_CHARS);
    if (!w.empty()) return w;
    w = MultiByteToWide(buf.data(), n, CP_ACP, 0);
    if (!w.empty()) return w;
    return MultiByteToWide(buf.data(), n, CP_UTF8, 0);
}

// 大小写不敏感的子串查找（只折叠 ASCII，汉字按原样比较）
bool FindNoCase(const wchar_t* hay, size_t n, const std::wstring& needle, size_t& pos) {
    if (needle.empty() || needle.size() > n) return false;
    const size_t last = n - needle.size();
    for (size_t i = 0; i <= last; ++i) {
        size_t j = 0;
        for (; j < needle.size(); ++j) {
            wchar_t a = hay[i + j], b = needle[j];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a + 32);
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b + 32);
            if (a != b) break;
        }
        if (j == needle.size()) { pos = i; return true; }
    }
    return false;
}

std::wstring MakeSnippet(const wchar_t* line, size_t len, size_t hitPos) {
    const size_t window = 34;
    size_t from = hitPos > window ? hitPos - window : 0;
    size_t to = std::min(len, hitPos + window * 2);
    std::wstring s;
    s.reserve(to - from + 4);
    if (from > 0) s += L"…";
    for (size_t i = from; i < to; ++i) {
        wchar_t c = line[i];
        if (c == L'\t' || c == L'\r' || c == L'\n') c = L' ';
        s.push_back(c);
    }
    // 压缩连续空格
    std::wstring out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (wchar_t c : s) {
        bool sp = (c == L' ');
        if (sp && prevSpace) continue;
        out.push_back(c);
        prevSpace = sp;
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    if (to < len) out += L"…";
    return out;
}

} // namespace

bool ReadPrefix(const std::wstring& path, uint64_t maxBytes, std::wstring& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::vector<char> buf;
    buf.reserve((size_t)std::min<uint64_t>(maxBytes, 64 * 1024));
    char chunk[64 * 1024];
    uint64_t total = 0;
    for (;;) {
        if (total >= maxBytes) break;
        DWORD want = (DWORD)std::min<uint64_t>(sizeof(chunk), maxBytes - total);
        DWORD got = 0;
        if (!ReadFile(h, chunk, want, &got, nullptr) || got == 0) break;
        buf.insert(buf.end(), chunk, chunk + got);
        total += got;
        if (got < want) break;
    }
    CloseHandle(h);
    if (buf.empty()) { out.clear(); return true; }
    out = Decode(buf);
    return true;
}

bool LooksBinary(const std::wstring& content) {
    size_t n = std::min<size_t>(content.size(), 8192);
    size_t ctrl = 0, nul = 0;
    for (size_t i = 0; i < n; ++i) {
        wchar_t c = content[i];
        if (c == 0) ++nul;
        else if (c < 0x20 && c != L'\t' && c != L'\n' && c != L'\r') ++ctrl;
    }
    if (nul > 0) return true;
    return n > 0 && ctrl * 100 > n * 2;
}

bool Find(const std::wstring& content, const std::wstring& query, Hit& hit) {
    if (query.empty() || content.empty()) return false;
    size_t lineNo = 1;
    size_t lineStart = 0;
    const size_t n = content.size();
    for (size_t i = 0; i <= n; ++i) {
        bool end = (i == n) || content[i] == L'\n';
        if (!end) continue;
        size_t lineEnd = i;
        if (lineEnd > lineStart && content[lineEnd - 1] == L'\r') --lineEnd;
        size_t pos = 0;
        if (FindNoCase(content.data() + lineStart, lineEnd - lineStart, query, pos)) {
            hit.line = (int)lineNo;
            hit.snippet = MakeSnippet(content.data() + lineStart, lineEnd - lineStart, pos);
            return true;
        }
        lineStart = i + 1;
        ++lineNo;
    }
    return false;
}

bool IsTextSuffix(const std::wstring& extLower) {
    static const wchar_t* kList[] = {
        L"txt", L"md", L"markdown", L"log", L"csv", L"tsv", L"json", L"jsonc", L"ini", L"cfg", L"conf",
        L"yaml", L"yml", L"toml", L"xml", L"html", L"htm", L"css", L"scss", L"less", L"js", L"mjs", L"cjs",
        L"ts", L"tsx", L"jsx", L"c", L"h", L"cc", L"cpp", L"cxx", L"hpp", L"hh", L"cs", L"java", L"kt",
        L"py", L"rb", L"go", L"rs", L"php", L"lua", L"sh", L"bat", L"cmd", L"ps1", L"sql", L"vue", L"svelte",
        L"tex", L"rst", L"adoc", L"properties", L"gradle", L"cmake", L"mk", L"gitignore", L"env", L"diff",
        L"patch", L"srt", L"ass", L"vtt", L"csv", L"reg", L"inf"
    };
    for (const wchar_t* e : kList) {
        if (extLower == e) return true;
    }
    return false;
}

} // namespace textfile
