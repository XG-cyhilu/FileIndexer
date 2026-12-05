#!/usr/bin/env python3
# 由 pinyin-data 生成紧凑 C++ 码表：常用汉字 -> 拼音音节索引（无声调，ü 记作 v）
# 用法: python gen_pinyin.py pinyin.txt ../src/pinyin_data.h
import sys, unicodedata, re

FIRST, LAST = 0x4E00, 0x9FFF   # CJK 基本区，文件名里 99% 的汉字都在这里

def main():
    src, dst = sys.argv[1], sys.argv[2]
    raw = {}
    pat = re.compile(r'^U\+([0-9A-Fa-f]+):\s*([^#]+)')
    with open(src, encoding='utf-8') as f:
        for line in f:
            m = pat.match(line.strip())
            if not m:
                continue
            cp = int(m.group(1), 16)
            py = m.group(2).split(',')[0].strip()
            raw[cp] = py

    def norm(py):
        s = unicodedata.normalize('NFD', py)
        s = ''.join(ch for ch in s if not unicodedata.combining(ch))
        s = s.replace('ü', 'v').replace('Ü', 'v')
        s = re.sub(r'[^a-z]', '', s.lower())
        return s

    # 〇 单独保留，作为基本区之外的补充
    chars = list(range(FIRST, LAST + 1))
    syl = []
    table = {}

    def intern(p):
        if p not in table:
            syl.append(p)
            table[p] = len(syl)      # 1 起编号，0 留给"未知"
        return table[p]

    zero = norm(raw.get(0x3007, 'ling'))
    if zero:
        intern(zero)
    idx = []
    for cp in chars:
        p = norm(raw.get(cp, ''))
        if not p:
            idx.append(0)
            continue
        idx.append(intern(p))

    # 校验：所有音节都必须是纯 ASCII
    for s in syl:
        assert s and all('a' <= c <= 'z' for c in s), s

    with open(dst, 'w', encoding='utf-8', newline='\n') as o:
        o.write('// 由 tools/gen_pinyin.py 生成，不要手改。\n')
        o.write('// 数据源: mozillazg/pinyin-data (Unihan kMandarin)，取首读音，去声调，ü->v\n')
        o.write('#pragma once\n#include <cstdint>\n\nnamespace pinyin_data {\n\n')
        o.write('constexpr int kFirst = 0x%04X;\nconstexpr int kLast  = 0x%04X;\n\n' % (FIRST, LAST))
        o.write('inline const wchar_t* const kSyllables[] = {\n    L""')
        for s in syl:
            o.write(', L"%s"' % s)
        o.write('\n};\n\n')
        o.write('inline const uint16_t kIndex[kLast - kFirst + 1] = {\n')
        for i in range(0, len(idx), 20):
            o.write('    ' + ','.join(str(v) for v in idx[i:i+20]) + ',\n')
        o.write('};\n\n} // namespace pinyin_data\n')
    print('syllables=%d chars=%d out=%s' % (len(syl), len(idx), dst))

if __name__ == '__main__':
    main()
