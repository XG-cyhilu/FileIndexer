#include "Pinyin.h"
#include "pinyin_data.h"

#include <cwctype>
#include <vector>

namespace py {
namespace {

const wchar_t* SyllableOf(wchar_t c) {
    if (c < pinyin_data::kFirst || c > pinyin_data::kLast) return nullptr;
    unsigned idx = pinyin_data::kIndex[c - pinyin_data::kFirst];
    if (idx == 0) return nullptr;
    return pinyin_data::kSyllables[idx];   // kSyllables[0] 是空串，编号 1 起
}

inline bool IsAsciiWord(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

std::vector<std::wstring> Tokens(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (IsCjk(c) || IsAsciiWord(c)) {
            cur.push_back(IsAsciiWord(c) ? (wchar_t)towlower(c) : c);
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

} // namespace

bool IsCjk(wchar_t c) {
    return (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) ||
           (c >= 0xF900 && c <= 0xFAFF);
}

std::wstring Full(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() * 3);
    for (wchar_t c : s) {
        if (IsCjk(c)) {
            if (const wchar_t* p = SyllableOf(c)) out += p;
            // 码表没有的字直接跳过，不影响其它字的匹配
        } else if (IsAsciiWord(c)) {
            out.push_back((wchar_t)towlower(c));
        }
    }
    return out;
}

std::wstring Initials(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (IsCjk(c)) {
            if (const wchar_t* p = SyllableOf(c); p && *p) out.push_back(*p);
        } else if (IsAsciiWord(c)) {
            out.push_back((wchar_t)towlower(c));
        }
    }
    return out;
}

bool Subsequence(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    size_t j = 0;
    for (size_t i = 0; i < hay.size() && j < needle.size(); ++i) {
        if (hay[i] == needle[j]) ++j;
    }
    return j == needle.size();
}

bool OneEditApart(const std::wstring& a, const std::wstring& b) {
    size_t la = a.size(), lb = b.size();
    if (la > lb) return OneEditApart(b, a);
    if (lb - la > 1) return false;
    size_t i = 0, j = 0;
    bool edited = false;
    while (i < la && j < lb) {
        if (a[i] == b[j]) { ++i; ++j; continue; }
        if (edited) return false;
        edited = true;
        if (la == lb) { ++i; ++j; }
        else { ++j; }
    }
    return true;
}

int Score(const std::wstring& nameLower, const std::wstring& pyFull, const std::wstring& pyInit,
          const std::wstring& qLower, const std::wstring& qFull, const std::wstring& qInit) {
    if (qLower.empty()) return 1;
    if (nameLower == qLower) return 130;
    if (nameLower.compare(0, qLower.size(), qLower) == 0) return 122;
    if (nameLower.find(qLower) != std::wstring::npos) return 112;

    // 拼音全拼：汉字查询和「直接敲拼音」的查询都走这里。
    // 不能因为 qFull == qLower 就跳过——"baogao" 本身就等于它自己的拼音。
    if (!qFull.empty()) {
        if (pyFull == qFull) return 104;
        if (pyFull.compare(0, qFull.size(), qFull) == 0) return 96;
        if (pyFull.find(qFull) != std::wstring::npos) return 90;
    }

    bool asciiQuery = true;
    for (wchar_t c : qInit) {
        if (!IsAsciiWord(c)) { asciiQuery = false; break; }
    }
    if (asciiQuery && qInit.size() >= 2 && pyInit.find(qInit) != std::wstring::npos) return 84;

    // 子序列：字符按顺序出现即可（"ndbg" 命中「年度报告」）
    if (qLower.size() >= 2 && Subsequence(nameLower, qLower)) return 62;
    if (qFull.size() >= 2 && qFull != qLower && Subsequence(pyFull, qFull)) return 56;

    // 一位纠错：只对够长的查询启用，短词纠错全是噪声
    if (qLower.size() >= 3) {
        for (const auto& tok : Tokens(nameLower)) {
            if (tok.size() >= 2 && OneEditApart(tok, qLower)) return 48;
        }
        if (qFull.size() >= 3 && OneEditApart(pyFull, qFull)) return 44;
    }
    return 0;
}

} // namespace py
