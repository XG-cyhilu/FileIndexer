// 索引模型：记录、扫描、JSON 缓存。
// 文件系统只读；JSON 走 xgcfg，路径与读取走 xgfs，线程与取消走 xgthread。
#pragma once
#include <xgthread/xgthread.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

enum class Cat { All, Doc, Image, Media, Code, Archive, Other };

const wchar_t* CatName(Cat c);

struct Record {
    std::wstring path;       // 完整路径
    std::wstring name;       // 文件名（含后缀）
    std::wstring nameLower;  // 小写文件名，匹配用
    std::wstring ext;        // 小写后缀，不含点
    std::wstring dir;        // 父目录
    std::wstring pyFull;     // 文件名拼音全拼（运行时算，不落盘）
    std::wstring pyInit;     // 文件名首字母
    uint64_t size = 0;
    int64_t ctimeMs = 0;     // 创建时间，Unix 毫秒
    int64_t mtimeMs = 0;     // 修改时间，Unix 毫秒
    bool isText = false;     // 后缀可解析且没超过正文上限
    int root = -1;           // 所属收录目录下标
    Cat cat = Cat::Other;
    std::vector<std::wstring> tags;
};

struct Settings {
    uint64_t contentMaxBytes = 2ull * 1024 * 1024;   // 单个文件最多读这么多正文
    uint64_t skipBytes = 50ull * 1024 * 1024;        // 超过就只记元数据，不读正文
    int idleMinutes = 20;                            // 多久没交互落盘
    int updateMode = 0;                              // 0 手动 / 1 定时 / 2 监听
    int diffSeconds = 60;                            // 定时模式的间隔
    std::vector<std::wstring> exclusions;            // 目录/文件名黑名单（小写比较）

    Settings();
};

struct ScanOutput {
    std::vector<Record> records;
    uint64_t skippedByRule = 0;
    uint64_t errors = 0;
};

// 递归扫描全部收录项（目录或单个文件）。取消时抛 xgthread::Cancelled。
void ScanRoots(const std::vector<std::wstring>& roots, const Settings& st, xgthread::CancelToken tok,
               std::atomic<uint64_t>& progress, ScanOutput& out);

// 派生字段：文件名、后缀、目录、分类、拼音。加载缓存后与扫描后都要调。
void FillDerived(Record& r);

// 小写 / 大小写不敏感比较
std::wstring Lower(const std::wstring& s);
bool IEquals(const std::wstring& a, const std::wstring& b);

class Store {
public:
    std::vector<std::wstring> roots;
    std::vector<Record> records;
    Settings settings;
    bool dirty = false;
    std::wstring lastError;
    int64_t lastSavedMs = 0;

    bool Load(const std::wstring& file);
    bool Save(const std::wstring& file);

    int IndexOfPath(const std::wstring& path) const;   // 大小写不敏感，找不到返回 -1
    void RemoveAt(size_t i);
    // 扫描结果并入现有索引：同路径保留标签；不在这次结果里的记录丢弃
    void Merge(ScanOutput& out);
    void Reset();
};

bool IsTextExt(const std::wstring& extLower);
Cat CategoryOf(const std::wstring& extLower);
