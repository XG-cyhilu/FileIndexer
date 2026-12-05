#include "Indexer.h"

#include <xgcfg/xgcfg.h>
#include <xgfs/xgfs.h>

#include "Pinyin.h"
#include "TextFile.h"
#include "Utf8.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <map>
#include <unordered_map>

namespace {

int64_t FileTimeToMs(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    if (u.QuadPart == 0) return 0;
    const uint64_t kEpoch = 116444736000000000ull;   // 1601-01-01 -> 1970-01-01
    if (u.QuadPart < kEpoch) return 0;
    return (int64_t)((u.QuadPart - kEpoch) / 10000ull);
}

int64_t NowMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return FileTimeToMs(ft);
}

bool InExclusions(const std::wstring& nameLower, const Settings& st) {
    for (const auto& e : st.exclusions) {
        if (nameLower == e) return true;
    }
    return false;
}

struct Walker {
    const Settings& st;
    xgthread::CancelToken tok;
    std::atomic<uint64_t>& progress;
    ScanOutput& out;
    int depthLimit = 48;

    void Walk(const std::wstring& dir, int rootIdx, int depth) {
        tok.ThrowIfCancelled();
        if (depth > depthLimit) return;

        std::wstring mask = dir;
        if (!mask.empty() && mask.back() != L'\\') mask += L'\\';
        mask += L'*';

        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(mask.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            ++out.errors;
            return;
        }
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            tok.ThrowIfCancelled();

            std::wstring name = fd.cFileName;
            std::wstring nameLower = Lower(name);
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (InExclusions(nameLower, st)) { ++out.skippedByRule; continue; }
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) { ++out.skippedByRule; continue; }
            // 不跟随 junction / 符号链接，避免环路与扫到别的卷
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ++out.skippedByRule; continue; }

            std::wstring path = dir;
            if (!path.empty() && path.back() != L'\\') path += L'\\';
            path += name;

            if (isDir) {
                Walk(path, rootIdx, depth + 1);
            } else {
                AddFile(path, nameLower, fd, rootIdx);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    void AddFile(const std::wstring& path, const std::wstring& nameLower, const WIN32_FIND_DATAW& fd, int rootIdx) {
        Record r;
        r.path = path;
        r.nameLower = nameLower;
        r.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        r.ctimeMs = FileTimeToMs(fd.ftCreationTime);
        r.mtimeMs = FileTimeToMs(fd.ftLastWriteTime);
        r.root = rootIdx;
        FillDerived(r);
        r.isText = IsTextExt(r.ext) && r.size <= st.skipBytes;
        out.records.push_back(std::move(r));
        progress.fetch_add(1, std::memory_order_relaxed);
    }
};

} // namespace

std::wstring Lower(const std::wstring& s) {
    std::wstring out = s;
    for (auto& c : out) c = (wchar_t)towlower(c);
    return out;
}

bool IEquals(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (towlower(a[i]) != towlower(b[i])) return false;
    }
    return true;
}

const wchar_t* CatName(Cat c) {
    switch (c) {
    case Cat::All: return L"全部";
    case Cat::Doc: return L"文档";
    case Cat::Image: return L"图片";
    case Cat::Media: return L"音视频";
    case Cat::Code: return L"代码";
    case Cat::Archive: return L"压缩包";
    default: return L"其他";
    }
}

Settings::Settings() {
    exclusions = {
        L".git", L".svn", L".hg", L"node_modules", L"__pycache__", L".venv", L"venv",
        L"$recycle.bin", L"system volume information", L"appdata", L".cache", L".gradle",
        L".idea", L".vs", L"packages", L"windowsapps", L"recovery", L"msocache"
    };
}

bool IsTextExt(const std::wstring& extLower) {
    if (textfile::IsTextSuffix(extLower)) return true;
    if (extLower.empty()) return false;   // 无后缀的当二进制，避免把 exe 之类当文本
    return false;
}

Cat CategoryOf(const std::wstring& e) {
    static const wchar_t* doc[] = {L"pdf", L"doc", L"docx", L"xls", L"xlsx", L"ppt", L"pptx", L"rtf",
                                   L"odt", L"ods", L"odp", L"epub", L"mobi", L"pages", L"numbers", L"key",
                                   L"txt", L"md", L"markdown", L"rst", L"log", L"csv", L"tsv",
                                   L"adoc", L"tex", L"srt", L"vtt", L"ass"};
    static const wchar_t* img[] = {L"png", L"jpg", L"jpeg", L"gif", L"bmp", L"webp", L"svg", L"ico",
                                   L"heic", L"tif", L"tiff", L"psd", L"raw", L"cr2", L"nef", L"avif"};
    static const wchar_t* med[] = {L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"flv", L"webm", L"m4v",
                                   L"mp3", L"wav", L"flac", L"aac", L"m4a", L"ogg", L"wma", L"opus", L"ape"};
    static const wchar_t* arc[] = {L"zip", L"rar", L"7z", L"tar", L"gz", L"bz2", L"xz", L"zst",
                                   L"iso", L"cab", L"lz4", L"tgz"};
    auto hit = [&](const wchar_t* const* list, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (e == list[i]) return true;
        }
        return false;
    };
    if (hit(doc, std::size(doc))) return Cat::Doc;
    if (hit(img, std::size(img))) return Cat::Image;
    if (hit(med, std::size(med))) return Cat::Media;
    if (hit(arc, std::size(arc))) return Cat::Archive;
    if (textfile::IsTextSuffix(e)) return Cat::Code;
    return Cat::Other;
}

void FillDerived(Record& r) {
    r.name = xgfs::FileName(r.path);
    std::wstring ext = xgfs::Extension(r.path);   // 含点
    if (!ext.empty() && ext[0] == L'.') ext.erase(ext.begin());
    r.ext = Lower(ext);
    r.dir = xgfs::Parent(r.path);
    r.nameLower = Lower(r.name);
    r.cat = CategoryOf(r.ext);
    r.pyFull = py::Full(r.name);
    r.pyInit = py::Initials(r.name);
}

void ScanRoots(const std::vector<std::wstring>& roots, const Settings& st, xgthread::CancelToken tok,
               std::atomic<uint64_t>& progress, ScanOutput& out) {
    out.records.clear();
    out.skippedByRule = 0;
    out.errors = 0;
    Walker w{st, tok, progress, out};
    for (size_t i = 0; i < roots.size(); ++i) {
        tok.ThrowIfCancelled();
        std::wstring root = xgfs::Normalize(roots[i]);
        if (root.empty()) { ++out.errors; continue; }
        if (xgfs::IsDir(root)) {
            w.Walk(root, (int)i, 0);
        } else if (xgfs::IsFile(root)) {
            Record r;
            r.path = root;
            r.root = (int)i;
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExW(root.c_str(), GetFileExInfoStandard, &fad)) {
                r.size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                r.ctimeMs = FileTimeToMs(fad.ftCreationTime);
                r.mtimeMs = FileTimeToMs(fad.ftLastWriteTime);
            }
            FillDerived(r);
            r.isText = IsTextExt(r.ext) && r.size <= st.skipBytes;
            out.records.push_back(std::move(r));
            progress.fetch_add(1, std::memory_order_relaxed);
        } else {
            ++out.errors;
        }
    }
}

// ---------------- Store ----------------

bool Store::Load(const std::wstring& file) {
    if (!xgfs::Exists(file)) return false;
    xgcfg::Config cfg;
    std::string err;
    if (!cfg.Load(file, &err)) {
        lastError = L"缓存读取失败: " + FromUtf8(err);
        return false;
    }
    const xgcfg::Value& root = cfg.Root();

    roots.clear();
    if (const xgcfg::Value* rs = root.Find("roots"); rs && rs->IsArray()) {
        for (size_t i = 0; i < rs->Size(); ++i) roots.push_back(FromUtf8(rs->At(i).AsString()));
    }
    if (const xgcfg::Value* s = root.Find("settings"); s && s->IsObject()) {
        if (const xgcfg::Value* v = s->Find("contentMaxBytes")) settings.contentMaxBytes = (uint64_t)v->AsInt((int64_t)settings.contentMaxBytes);
        if (const xgcfg::Value* v = s->Find("skipBytes")) settings.skipBytes = (uint64_t)v->AsInt((int64_t)settings.skipBytes);
        if (const xgcfg::Value* v = s->Find("idleMinutes")) settings.idleMinutes = (int)v->AsInt(settings.idleMinutes);
        if (const xgcfg::Value* v = s->Find("updateMode")) settings.updateMode = (int)v->AsInt(settings.updateMode);
        if (const xgcfg::Value* v = s->Find("diffSeconds")) settings.diffSeconds = (int)v->AsInt(settings.diffSeconds);
        if (const xgcfg::Value* v = s->Find("exclusions"); v && v->IsArray()) {
            settings.exclusions.clear();
            for (size_t i = 0; i < v->Size(); ++i) settings.exclusions.push_back(Lower(FromUtf8(v->At(i).AsString())));
        }
    }

    records.clear();
    if (const xgcfg::Value* rs = root.Find("records"); rs && rs->IsArray()) {
        records.reserve(rs->Size());
        for (size_t i = 0; i < rs->Size(); ++i) {
            const xgcfg::Value& o = rs->At(i);
            if (!o.IsObject()) continue;
            Record r;
            if (const xgcfg::Value* v = o.Find("p")) r.path = FromUtf8(v->AsString());
            if (r.path.empty()) continue;
            if (const xgcfg::Value* v = o.Find("s")) r.size = (uint64_t)v->AsInt();
            if (const xgcfg::Value* v = o.Find("c")) r.ctimeMs = v->AsInt();
            if (const xgcfg::Value* v = o.Find("m")) r.mtimeMs = v->AsInt();
            if (const xgcfg::Value* v = o.Find("t")) r.isText = v->AsBool();
            if (const xgcfg::Value* v = o.Find("r")) r.root = (int)v->AsInt(-1);
            if (const xgcfg::Value* v = o.Find("g"); v && v->IsArray()) {
                for (size_t k = 0; k < v->Size(); ++k) r.tags.push_back(FromUtf8(v->At(k).AsString()));
            }
            FillDerived(r);
            records.push_back(std::move(r));
        }
    }
    lastSavedMs = NowMs();
    dirty = false;
    return true;
}

bool Store::Save(const std::wstring& file) {
    xgcfg::Value root;
    root.EnsureObject();
    int ver = 1;
    root.SetKey("version", xgcfg::Value(ver));

    xgcfg::Value arr;
    arr.EnsureArray();
    for (const auto& r : roots) arr.Push(xgcfg::Value(ToUtf8(r)));
    root.SetKey("roots", arr);

    xgcfg::Value st;
    st.EnsureObject();
    st.SetKey("contentMaxBytes", xgcfg::Value((int64_t)settings.contentMaxBytes));
    st.SetKey("skipBytes", xgcfg::Value((int64_t)settings.skipBytes));
    st.SetKey("idleMinutes", xgcfg::Value(settings.idleMinutes));
    st.SetKey("updateMode", xgcfg::Value(settings.updateMode));
    st.SetKey("diffSeconds", xgcfg::Value(settings.diffSeconds));
    xgcfg::Value ex;
    ex.EnsureArray();
    for (const auto& e : settings.exclusions) ex.Push(xgcfg::Value(ToUtf8(e)));
    st.SetKey("exclusions", ex);
    root.SetKey("settings", st);

    xgcfg::Value recs;
    recs.EnsureArray();
    for (const auto& r : records) {
        xgcfg::Value o;
        o.EnsureObject();
        o.SetKey("p", xgcfg::Value(ToUtf8(r.path)));
        o.SetKey("s", xgcfg::Value((int64_t)r.size));
        o.SetKey("c", xgcfg::Value(r.ctimeMs));
        o.SetKey("m", xgcfg::Value(r.mtimeMs));
        o.SetKey("t", xgcfg::Value(r.isText));
        o.SetKey("r", xgcfg::Value((int64_t)r.root));
        if (!r.tags.empty()) {
            xgcfg::Value g;
            g.EnsureArray();
            for (const auto& t : r.tags) g.Push(xgcfg::Value(ToUtf8(t)));
            o.SetKey("g", g);
        }
        recs.Push(std::move(o));
    }
    root.SetKey("records", recs);

    xgcfg::Config cfg;
    cfg.Root() = std::move(root);
    std::string err;
    if (!cfg.SaveAs(file, false, &err)) {
        lastError = L"缓存写入失败: " + FromUtf8(err);
        return false;
    }
    dirty = false;
    lastSavedMs = NowMs();
    return true;
}

int Store::IndexOfPath(const std::wstring& path) const {
    for (size_t i = 0; i < records.size(); ++i) {
        if (IEquals(records[i].path, path)) return (int)i;
    }
    return -1;
}

void Store::RemoveAt(size_t i) {
    if (i >= records.size()) return;
    records.erase(records.begin() + (ptrdiff_t)i);
    dirty = true;
}

void Store::Merge(ScanOutput& out) {
    std::unordered_map<std::wstring, const Record*> old;
    old.reserve(records.size() * 2);
    for (const auto& r : records) old[Lower(r.path)] = &r;

    std::vector<Record> merged;
    merged.reserve(out.records.size());
    for (auto& r : out.records) {
        auto it = old.find(Lower(r.path));
        if (it != old.end()) r.tags = it->second->tags;
        merged.push_back(std::move(r));
    }
    records = std::move(merged);
    dirty = true;
}

void Store::Reset() {
    roots.clear();
    records.clear();
    dirty = true;
}
