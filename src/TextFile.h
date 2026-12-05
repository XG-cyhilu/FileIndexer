// 只读文本探测：编码识别、前缀读取、不区分大小写的逐行查找。
// 所有打开都是 GENERIC_READ + 共享读写删，绝不写回。
#pragma once
#include <cstdint>
#include <string>

namespace textfile {

struct Hit {
    int line = 0;            // 1 起
    std::wstring snippet;    // 命中行的一小段上下文
};

// 读文件前 maxBytes 字节并解码为宽字符。返回 false 表示打开/读取失败。
bool ReadPrefix(const std::wstring& path, uint64_t maxBytes, std::wstring& out);

// 文本里是否含有看起来像二进制的字节（NUL 过多）
bool LooksBinary(const std::wstring& content);

// 在正文里找 query（大小写不敏感）。命中返回 true 并填 hit。
bool Find(const std::wstring& content, const std::wstring& query, Hit& hit);

// 后缀是否属于默认可解析正文的类型（不含点，小写）
bool IsTextSuffix(const std::wstring& extLower);

} // namespace textfile
