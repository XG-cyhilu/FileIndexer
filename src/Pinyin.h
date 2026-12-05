// 文件名匹配：汉字转拼音（全拼/首字母）、子序列与一位纠错。
// 码表见 pinyin_data.h，由 tools/gen_pinyin.py 生成。
#pragma once
#include <string>

namespace py {

bool IsCjk(wchar_t c);

// 汉字转拼音全拼；ASCII 字母数字原样保留并转小写；标点、空白、符号直接丢弃。
std::wstring Full(const std::wstring& s);

// 首字母串：汉字取拼音首字母，ASCII 原样小写。例如「年度报告 v2」-> "ndbgv2"
std::wstring Initials(const std::wstring& s);

// needle 的字符是否按顺序出现在 hay 中（不要求连续）
bool Subsequence(const std::wstring& hay, const std::wstring& needle);

// 编辑距离是否恰好 <= 1（含替换/插入/删除各一次）
bool OneEditApart(const std::wstring& a, const std::wstring& b);

// 相关度打分：0 表示不匹配。分数越高越靠前。
// nameLower: 文件名小写；pyFull/pyInit: 预计算的拼音；q*: 查询词的对应形式。
int Score(const std::wstring& nameLower, const std::wstring& pyFull, const std::wstring& pyInit,
          const std::wstring& qLower, const std::wstring& qFull, const std::wstring& qInit);

} // namespace py
