// 文件索引器 —— 只读、低占用、按名字/拼音/时间/正文找文件。
// UI: VCUI；文件与路径: xgfs；JSON 缓存: xgcfg；线程: xgthread；目录监听: xgwatch。
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <vcui/vcui.h>
#include <xgfs/xgfs.h>
#include <xgthread/xgthread.h>
#include <xgwatch/xgwatch.h>

#include "Indexer.h"
#include "Pinyin.h"
#include "TextFile.h"

namespace {

// 覆盖层卡片：自绘底色/描边/阴影，子项用绝对坐标摆。
class OverlayCard : public vcui::Widget {
public:
    void LayoutChildren() override {
        D2D1_RECT_F in = Content();
        for (auto& k : Children()) {
            if (!k->Visible) continue;
            k->Arrange(D2D1_RECT_F{in.left + k->X, in.top + k->Y, in.left + k->X + k->W, in.top + k->Y + k->H});
        }
    }
    void Paint(vcui::PaintCtx& ctx) override {
        if (!Visible) return;
        float r = ctx.m.radiusCard;
        ctx.g.Shadow(fr_, r, 14.f, 6.f, D2D1_COLOR_F{0.f, 0.f, 0.f, ctx.t.dark ? .34f : .10f});
        ctx.g.RoundRect(fr_, r, ctx.t.kp);
        ctx.g.StrokeRect(fr_, r, ctx.t.border, 1.f);
    }
};

constexpr UINT kTimerTick = 0xA1;    // 80ms：跑主线程队列、刷新状态、判空闲
constexpr UINT kMsgDrop = WM_APP + 1;

int64_t NowMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    const uint64_t epoch = 116444736000000000ull;
    if (u.QuadPart < epoch) return 0;
    return (int64_t)((u.QuadPart - epoch) / 10000ull);
}

std::wstring Thousands(uint64_t v) {
    std::wstring s = std::to_wstring(v);
    std::wstring out;
    int n = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (n && n % 3 == 0) out.push_back(L',');
        out.push_back(*it);
        ++n;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::wstring FmtSize(uint64_t b) {
    wchar_t buf[64];
    if (b >= 1024ull * 1024 * 1024) swprintf_s(buf, L"%.1f GB", b / 1073741824.0);
    else if (b >= 1024ull * 1024) swprintf_s(buf, L"%.1f MB", b / 1048576.0);
    else if (b >= 1024) swprintf_s(buf, L"%.0f KB", b / 1024.0);
    else swprintf_s(buf, L"%llu B", (unsigned long long)b);
    return buf;
}

std::wstring FmtDate(int64_t ms) {
    if (ms <= 0) return L"—";
    time_t t = (time_t)(ms / 1000);
    tm lt{};
    localtime_s(&lt, &t);
    wchar_t buf[32];
    swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    return buf;
}

// 1 今天 / 2 七天内 / 3 三十天内 / 4 更早
int TimeBucket(int64_t ms) {
    time_t now = time(nullptr);
    time_t t = (time_t)(ms / 1000);
    tm nt{}, ot{};
    localtime_s(&nt, &now);
    localtime_s(&ot, &t);
    if (nt.tm_year == ot.tm_year && nt.tm_yday == ot.tm_yday) return 1;
    int64_t days = (int64_t)((now - t) / 86400);
    if (days <= 7) return 2;
    if (days <= 30) return 3;
    return 4;
}

enum class Facet { All, Cat, Ext, Time, Size, Root, Tag };

struct Row : vcui::ListRow {
    int index = -1;
};

struct App {
    vcui::Surface* surface = nullptr;
    Store store;
    std::wstring cachePath;

    // 控件
    vcui::Input* search = nullptr;
    vcui::Checkbox* contentOn = nullptr;
    vcui::Dropdown* sortDrop = nullptr;
    vcui::VirtualList* list = nullptr;
    vcui::ScrollView* sideScroll = nullptr;
    vcui::Stack* sideBox = nullptr;
    vcui::Label* status = nullptr;
    vcui::Label* hint = nullptr;
    vcui::Stack* tagBar = nullptr;
    std::shared_ptr<vcui::Widget> tagBarPtr;
    bool tagOverlayOpen = false;
    vcui::Label* tagTitle = nullptr;
    vcui::Input* tagInput = nullptr;

    // 设置面板
    std::shared_ptr<vcui::Widget> setPanelPtr;
    bool setOverlayOpen = false;
    vcui::Input* setExclusions = nullptr;
    vcui::Input* setContentMb = nullptr;
    vcui::Input* setSkipMb = nullptr;
    vcui::Input* setIdleMin = nullptr;

    // 过滤与结果
    Facet facet = Facet::All;
    int facetVal = 0;
    std::wstring facetTag;
    int sortMode = 0;
    std::wstring query;
    std::wstring qFull, qInit;
    std::vector<std::pair<int, int>> results;   // {记录下标, 分数}
    std::unordered_map<int, textfile::Hit> contentHits;
    int selected = -1;
    int tagTarget = -1;

    // 异步
    xgthread::Pool pool{1};
    xgthread::MainQueue uiQueue;
    xgthread::CancelToken scanTok, searchTok;
    std::atomic<uint64_t> scanFiles{0};
    std::atomic<uint64_t> searchFiles{0};
    bool scanning = false;
    bool contentSearching = false;
    bool searchDirty = false;
    int searchGen = 0;
    int64_t searchAt = 0;
    int64_t lastActivity = 0;
    int64_t lastStatus = 0;

    // 状态栏上的临时提示（替代会遮住工具栏的浮层提示条）
    std::wstring flashMsg;
    int64_t flashUntil = 0;
    bool flashErr = false;

    void InitPaths();
    void BuildUi(vcui::Widget& body);
    void AttachWindow();
    void AfterCreate();

    void Touch() { lastActivity = NowMs(); }
    void MarkDirty() { store.dirty = true; }
    bool SaveCache();

    void PickFolders();
    void AddRoots(const std::vector<std::wstring>& paths);
    void StartScan();
    void OnScanDone(ScanOutput&& out);

    bool PassFilter(const Record& r) const;
    void RunSearch();
    void StartContentSearch(const std::wstring& qLower);
    void ApplyContentResults(std::vector<std::pair<std::wstring, textfile::Hit>>&& hits, int gen);

    void RebuildSidebar();
    void RefreshList();
    void UpdateStatus(bool force = false);
    void Flash(const std::wstring& text, bool err = false, float seconds = 3.f);
    void SortResults();
    void AddSideItem(const std::wstring& title, const std::wstring& count, Facet f, int val,
                     const std::wstring& tag);
    void AddSideRootItem(const std::wstring& title, const std::wstring& count, int rootIndex);
    void AddSideHeader(const std::wstring& text);

    void ShowRootMenu(int rootIndex, float x, float y);
    void RemoveRoot(int rootIndex);

    void OpenSettings();
    void SaveSettings();
    void CloseSettings();

    void ShowMenu(int resultIndex, float x, float y);
    void OpenRecord(int resultIndex);
    void RevealRecord(int resultIndex);
    void CopyPath(int resultIndex);
    void BeginTag(int resultIndex);
    void CommitTag();
    void ClearTags();
    void CloseTagPanel();

    void OnTick();
};

App* g_app = nullptr;
WNDPROC g_oldProc = nullptr;

LRESULT CALLBACK IndexerWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    App* app = g_app;
    if (app) {
        if (msg == WM_DROPFILES) {
            HDROP drop = (HDROP)wp;
            UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> paths;
            for (UINT i = 0; i < n; ++i) {
                wchar_t buf[MAX_PATH * 2] = {};
                UINT len = DragQueryFileW(drop, i, buf, (UINT)std::size(buf));
                if (len) paths.emplace_back(buf, len);
            }
            DragFinish(drop);
            app->Touch();
            app->AddRoots(paths);
            return 0;
        }
        if (msg == WM_TIMER && wp == kTimerTick) {
            app->OnTick();
            return 0;
        }
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_KEYDOWN || msg == WM_MOUSEWHEEL) {
            app->Touch();
        }
    }
    if (g_oldProc) return CallWindowProcW(g_oldProc, h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

std::wstring ShortDir(const std::wstring& dir, size_t maxLen = 78) {
    if (dir.size() <= maxLen) return dir;
    return L"…" + dir.substr(dir.size() - (maxLen - 1));
}

// ---------------- 生命周期 ----------------

void App::InitPaths() {
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    std::wstring dir = xgfs::Parent(exe);
    if (dir.empty()) dir = L".";
    cachePath = xgfs::Join(dir, L"index.json");
}

void App::BuildUi(vcui::Widget& body) {
    auto page = vcui::VBox(0.f);
    body.Add(page);

    // 顶栏
    auto top = vcui::HBox(8.f);
    top->PL = 14.f; top->PR = 14.f; top->PT = 10.f; top->PB = 10.f;
    top->Cross = vcui::Stack::Center;

    search = new vcui::Input(L"输入文件名、拼音或关键词…");
    auto searchPtr = std::shared_ptr<vcui::Input>(search);
    search->Grow = 1.f;
    search->H = 36.f;
    search->Changed = [this](const std::wstring& t) {
        query = t;
        searchDirty = true;
        searchAt = NowMs();
        Touch();
    };
    search->Submitted = [this] {
        searchDirty = false;
        RunSearch();
    };
    top->Add(searchPtr);

    contentOn = new vcui::Checkbox(L"搜内容", false);
    auto contentPtr = std::shared_ptr<vcui::Checkbox>(contentOn);
    contentOn->Changed = [this](bool on) {
        Touch();
        RunSearch();
        UpdateStatus(true);
    };
    top->Add(contentPtr);

    sortDrop = new vcui::Dropdown({L"相关度", L"修改时间", L"创建时间", L"大小", L"文件名"}, 0);
    auto sortPtr = std::shared_ptr<vcui::Dropdown>(sortDrop);
    sortDrop->W = 120.f;
    sortDrop->Changed = [this](int i) {
        sortMode = i;
        Touch();
        SortResults();
        RefreshList();
    };
    top->Add(sortPtr);

    auto addBtn = std::make_shared<vcui::Button>(L"添加目录");
    addBtn->W = 96.f;
    addBtn->Clicked = [this] {
        Touch();
        PickFolders();
    };
    top->Add(addBtn);

    auto refreshBtn = std::make_shared<vcui::Button>(L"重新扫描");
    refreshBtn->W = 96.f;
    refreshBtn->Clicked = [this] {
        Touch();
        StartScan();
    };
    top->Add(refreshBtn);

    auto setBtn = std::make_shared<vcui::IconButton>(L"\uE713");
    setBtn->W = 34.f;
    setBtn->H = 34.f;
    setBtn->Tooltip = L"设置";
    setBtn->Clicked = [this] { OpenSettings(); };
    top->Add(std::shared_ptr<vcui::Widget>(setBtn));

    page->Add(top);

    // 中部：侧栏 + 结果
    auto mid = vcui::HBox(0.f);
    mid->Grow = 1.f;

    sideScroll = new vcui::ScrollView();
    auto sidePtr = std::shared_ptr<vcui::ScrollView>(sideScroll);
    sideScroll->W = 196.f;
    sideScroll->Grow = 0.f;   // ScrollView 构造里默认 Grow=1，会把 Width 撑掉
    sideScroll->PL = 8.f; sideScroll->PR = 4.f; sideScroll->PT = 4.f; sideScroll->PB = 8.f;
    sideBox = new vcui::Stack(vcui::Stack::Col, 1.f);
    auto sideBoxPtr = std::shared_ptr<vcui::Stack>(sideBox);
    sideBox->PL = 4.f; sideBox->PR = 4.f;
    sideScroll->Add(sideBoxPtr);
    mid->Add(sidePtr);

    auto sep = std::make_shared<vcui::Divider>();
    sep->Vertical = true;
    mid->Add(sep);

    auto right = vcui::VBox(0.f);
    right->Grow = 1.f;
    right->PL = 18.f;   // 与侧栏拉开一点距离
    right->PR = 14.f;

    list = new vcui::VirtualList();
    auto listPtr = std::shared_ptr<vcui::VirtualList>(list);
    list->Grow = 1.f;
    list->RowHeight = 64.f;
    list->Build = [this](int index) -> std::shared_ptr<vcui::Widget> {
        auto row = std::make_shared<Row>();
        row->H = 64.f;
        Row* raw = row.get();
        row->Clicked = [this, raw] { selected = raw->index; };
        row->DoubleClicked = [this, raw] {
            if (raw->index >= 0 && raw->index < (int)results.size()) OpenRecord(raw->index);
        };
        row->RightClicked = [this, raw](float x, float y) {
            if (raw->index >= 0) ShowMenu(raw->index, x, y);
        };
        return row;
    };
    list->Bind = [this](vcui::Widget& w, int index) {
        auto& row = static_cast<Row&>(w);
        row.index = index;
        if (index < 0 || index >= (int)results.size()) {
            row.Title.clear();
            row.Sub.clear();
            row.Right.clear();
            return true;
        }
        const Record& r = store.records[results[index].first];
        row.Title = r.name;
        auto it = contentHits.find(results[index].first);
        if (it != contentHits.end()) {
            wchar_t buf[160];
            swprintf_s(buf, L"第 %d 行 · ", it->second.line);
            row.Sub = buf + it->second.snippet;
        } else {
            row.Sub = ShortDir(r.dir);
        }
        row.Right = FmtSize(r.size) + L"  " + FmtDate(r.mtimeMs);
        row.Selected = (selected == index);
        row.Tooltip = r.path;
        return true;
    };
    right->Add(listPtr);

    // 标签编辑条（覆盖层，默认隐藏；打开时按客户区尺寸定位）
    tagBar = new vcui::Stack(vcui::Stack::Row, 8.f);
    tagBarPtr = std::shared_ptr<vcui::Widget>(tagBar);
    tagBar->PL = 14.f; tagBar->PR = 14.f; tagBar->PT = 6.f; tagBar->PB = 8.f;
    tagBar->H = 46.f;
    tagBar->Cross = vcui::Stack::Center;
    tagBar->Visible = false;
    tagTitle = new vcui::Label(L"标签", 12.f, 600);
    tagBar->Add(std::shared_ptr<vcui::Label>(tagTitle));
    tagInput = new vcui::Input(L"输入标签后按回车");
    auto tagInputPtr = std::shared_ptr<vcui::Input>(tagInput);
    tagInput->Grow = 1.f;
    tagInput->H = 32.f;
    tagInput->Submitted = [this] {
        CommitTag();
    };
    tagBar->Add(tagInputPtr);
    auto tagAdd = std::make_shared<vcui::Button>(L"加上");
    tagAdd->W = 72.f;
    tagAdd->Clicked = [this] { CommitTag(); };
    tagBar->Add(tagAdd);
    auto tagClear = std::make_shared<vcui::Button>(L"清除全部标签");
    tagClear->W = 108.f;
    tagClear->Clicked = [this] { ClearTags(); };
    tagBar->Add(tagClear);
    auto tagClose = std::make_shared<vcui::IconButton>(L"\uE711");
    tagClose->Clicked = [this] { CloseTagPanel(); };
    tagBar->Add(tagClose);

    mid->Add(right);
    page->Add(mid);

    // 状态栏
    auto bottom = vcui::HBox(8.f);
    bottom->PL = 16.f; bottom->PR = 16.f; bottom->PT = 3.f; bottom->PB = 7.f;
    bottom->Cross = vcui::Stack::Center;
    status = new vcui::Label(L"", 12.f, 400);
    auto statusPtr = std::shared_ptr<vcui::Label>(status);
    status->Grow = 1.f;
    status->Ellipsis = true;
    bottom->Add(statusPtr);
    hint = new vcui::Label(L"双击打开 · 右键更多 · 点「添加目录」或拖文件夹进来可收录", 12.f, 400);
    auto hintPtr = std::shared_ptr<vcui::Label>(hint);
    bottom->Add(hintPtr);
    page->Add(bottom);

    // 设置面板（覆盖层，默认隐藏）
    {
        const float kPad = 20.f, kW = 600.f, kH = 276.f;
        auto card = new OverlayCard();
        card->W = kW; card->H = kH;
        card->PL = card->PR = card->PT = card->PB = kPad;
        card->Visible = false;
        setPanelPtr = std::shared_ptr<vcui::Widget>(card);

        auto put = [card](const std::shared_ptr<vcui::Widget>& w, float x, float y, float ww, float hh) {
            w->X = x; w->Y = y; w->W = ww; w->H = hh;
            card->Add(w);
            return w;
        };

        put(std::make_shared<vcui::Label>(L"设置", 15.f, 600), 0, 0, 240, 22);
        put(std::make_shared<vcui::Label>(L"保存后立即生效；排除名单与体积阈值在下一次扫描时起作用", 11.f, 400), 0,
            26, 560, 18);

        put(std::make_shared<vcui::Label>(L"排除名单", 12.f, 400), 0, 62, 76, 30);
        auto ex = std::make_shared<vcui::Input>(L"多个用逗号分隔，例如 .git, node_modules");
        setExclusions = ex.get();
        ex->H = 34.f;
        put(ex, 84, 58, 476, 34);

        put(std::make_shared<vcui::Label>(L"正文上限 MB", 12.f, 400), 0, 108, 170, 18);
        put(std::make_shared<vcui::Label>(L"跳过大文件 MB", 12.f, 400), 190, 108, 170, 18);
        put(std::make_shared<vcui::Label>(L"空闲落盘 分钟", 12.f, 400), 380, 108, 170, 18);

        auto cm = std::make_shared<vcui::Input>(L"2");
        setContentMb = cm.get();
        cm->CharFilter = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
        cm->MaxLength = 5;
        put(cm, 0, 128, 150, 34);

        auto sk = std::make_shared<vcui::Input>(L"50");
        setSkipMb = sk.get();
        sk->CharFilter = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
        sk->MaxLength = 6;
        put(sk, 190, 128, 150, 34);

        auto id = std::make_shared<vcui::Input>(L"20");
        setIdleMin = id.get();
        id->CharFilter = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
        id->MaxLength = 4;
        put(id, 380, 128, 150, 34);

        put(std::make_shared<vcui::Label>(L"排除名单按目录名 / 文件名匹配，忽略大小写；超过体积上限的文件只记元数据、不读正文",
                                          11.f, 400),
            0, 178, 560, 18);

        auto cancelBtn = std::make_shared<vcui::Button>(L"关闭");
        cancelBtn->Clicked = [this] { CloseSettings(); };
        put(cancelBtn, 400, 222, 76, 32);
        auto saveBtn = std::make_shared<vcui::Button>(L"保存");
        saveBtn->Clicked = [this] { SaveSettings(); };
        put(saveBtn, 484, 222, 76, 32);
    }
}

void App::AttachWindow() {
    HWND hwnd = surface->Hwnd();
    DragAcceptFiles(hwnd, TRUE);
    g_oldProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)&IndexerWndProc);
    (void)g_oldProc;
    SetTimer(hwnd, kTimerTick, 80, nullptr);
}

void App::AfterCreate() {
    if (surface) {
        const auto& t = surface->Th().t;
        if (status) status->Color = t.text2;
        if (hint) hint->Color = t.text3;
        if (tagTitle) tagTitle->Color = t.text2;
        surface->SetInfoBarWidth(460.f);
    }
    Touch();
    RebuildSidebar();
    RunSearch();
    if (!store.roots.empty()) StartScan();
    UpdateStatus(true);
}

bool App::SaveCache() {
    if (cachePath.empty()) return false;
    bool ok = store.Save(cachePath);
    UpdateStatus(true);
    return ok;
}

// ---------------- 收录 ----------------

void App::PickFolders() {
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        Flash(L"打开系统文件对话框失败", true);
        return;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"选择要收录的目录（可多选）");

    std::vector<std::wstring> paths;
    if (SUCCEEDED(dlg->Show(surface->Hwnd()))) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dlg->GetResults(&items)) && items) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                    PWSTR raw = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw) {
                        paths.emplace_back(raw);
                        CoTaskMemFree(raw);
                    }
                    item->Release();
                }
            }
            items->Release();
        }
    }
    dlg->Release();
    if (!paths.empty()) AddRoots(paths);
}

void App::AddRoots(const std::vector<std::wstring>& paths) {
    int added = 0;
    for (const auto& p : paths) {
        std::wstring n = xgfs::Normalize(p);
        if (n.empty()) continue;
        bool dup = false;
        for (const auto& r : store.roots) {
            if (IEquals(r, n)) { dup = true; break; }
        }
        if (!dup) {
            store.roots.push_back(n);
            ++added;
        }
    }
    if (!added) {
        Flash(L"这些目录已经在收录列表里了");
        return;
    }
    MarkDirty();
    RebuildSidebar();
    StartScan();
}

void App::StartScan() {
    if (scanning) {
        Flash(L"正在扫描，请稍候");
        return;
    }
    if (store.roots.empty()) {
        Flash(L"还没有收录任何目录", true);
        return;
    }
    scanning = true;
    scanFiles.store(0);
    scanTok = xgthread::CancelToken();
    auto tok = scanTok;
    auto roots = store.roots;
    Settings st = store.settings;

    pool.Post([this, roots, st, tok] {
        ScanOutput out;
        try {
            ScanRoots(roots, st, tok, scanFiles, out);
        } catch (const xgthread::Cancelled&) {
            uiQueue.Post([this] {
                scanning = false;
                UpdateStatus(true);
            });
            return;
        } catch (...) {
            uiQueue.Post([this] {
                scanning = false;
                UpdateStatus(true);
            });
            return;
        }
        uiQueue.Post([this, out = std::move(out)]() mutable { OnScanDone(std::move(out)); });
    });
    UpdateStatus(true);
}

void App::OnScanDone(ScanOutput&& out) {
    scanning = false;
    size_t before = store.records.size();
    store.Merge(out);
    MarkDirty();
    RebuildSidebar();
    RunSearch();

    wchar_t buf[256];
    swprintf_s(buf, L"扫描完成：%s 个文件（新增 %s，跳过规则 %s，错误目录 %llu）",
               Thousands(store.records.size()).c_str(),
               Thousands(store.records.size() >= before ? store.records.size() - before : 0).c_str(),
               Thousands(out.skippedByRule).c_str(), (unsigned long long)out.errors);
    Flash(buf);
    UpdateStatus(true);
    Touch();
}

// ---------------- 过滤与搜索 ----------------

bool App::PassFilter(const Record& r) const {
    switch (facet) {
    case Facet::All: return true;
    case Facet::Cat: return (int)r.cat == facetVal;
    case Facet::Ext: return IEquals(r.ext, facetTag);
    case Facet::Time: return TimeBucket(r.mtimeMs) == facetVal;
    case Facet::Size:
        if (facetVal == 1) return r.size >= 100ull * 1024 * 1024;
        if (facetVal == 2) return r.size < 10ull * 1024;
        return true;
    case Facet::Root: return r.root == facetVal;
    case Facet::Tag:
        for (const auto& t : r.tags)
            if (IEquals(t, facetTag)) return true;
        return false;
    }
    return true;
}

void App::RunSearch() {
    searchDirty = false;
    searchTok.Cancel();          // 停掉上一轮内容搜索
    contentSearching = false;
    contentHits.clear();
    ++searchGen;

    std::wstring q = query;
    std::wstring ql = Lower(q);
    // 去掉首尾空白
    size_t b = ql.find_first_not_of(L" \t");
    size_t e = ql.find_last_not_of(L" \t");
    ql = (b == std::wstring::npos) ? L"" : ql.substr(b, e - b + 1);
    qFull = ql.empty() ? L"" : py::Full(ql);
    qInit = ql.empty() ? L"" : py::Initials(ql);

    results.clear();
    results.reserve(store.records.size());
    for (size_t i = 0; i < store.records.size(); ++i) {
        const Record& r = store.records[i];
        if (!PassFilter(r)) continue;
        int score = ql.empty() ? 1 : py::Score(r.nameLower, r.pyFull, r.pyInit, ql, qFull, qInit);
        if (!ql.empty() && score <= 0) continue;
        results.emplace_back((int)i, score);
    }
    SortResults();
    RefreshList();

    if (contentOn && contentOn->On && !ql.empty()) {
        bool hasText = false;
        for (const auto& r : store.records) {
            if (r.isText) { hasText = true; break; }
        }
        if (hasText) StartContentSearch(ql);
    }
}

void App::StartContentSearch(const std::wstring& ql) {
    contentSearching = true;
    searchFiles.store(0);
    searchTok = xgthread::CancelToken();
    auto tok = searchTok;
    int gen = ++searchGen;

    // 候选：通过筛选、可解析正文的文件，最近的优先；最多 4000 个，避免一次读穿磁盘
    std::vector<int> idxs;
    idxs.reserve(store.records.size());
    for (size_t i = 0; i < store.records.size(); ++i) {
        const Record& r = store.records[i];
        if (!r.isText || r.size == 0) continue;
        if (!PassFilter(r)) continue;
        idxs.push_back((int)i);
    }
    std::sort(idxs.begin(), idxs.end(), [this](int a, int b) {
        return store.records[a].mtimeMs > store.records[b].mtimeMs;
    });
    if (idxs.size() > 4000) idxs.resize(4000);

    auto cand = std::make_shared<std::vector<std::wstring>>();
    cand->reserve(idxs.size());
    for (int i : idxs) cand->push_back(store.records[i].path);

    const uint64_t maxBytes = store.settings.contentMaxBytes;
    pool.Post([this, tok, cand, ql, maxBytes, gen] {
        std::vector<std::pair<std::wstring, textfile::Hit>> hits;
        uint64_t budget = 640ull * 1024 * 1024;   // 一轮最多读这么多，超了就停
        int n = 0;
        for (const auto& path : *cand) {
            if (tok.Cancelled()) return;
            if (budget == 0) break;
            if (hits.size() >= 1500) break;

            std::wstring text;
            if (!textfile::ReadPrefix(path, maxBytes, text)) continue;
            budget -= (uint64_t)std::min<uint64_t>(budget, text.size() * 2 + 64);
            ++n;
            searchFiles.store((uint64_t)n, std::memory_order_relaxed);

            if (text.empty() || textfile::LooksBinary(text)) continue;
            textfile::Hit hit;
            if (textfile::Find(text, ql, hit)) hits.emplace_back(path, std::move(hit));
        }
        if (tok.Cancelled()) return;
        uiQueue.Post([this, hits = std::move(hits), gen]() mutable {
            ApplyContentResults(std::move(hits), gen);
        });
    });
    UpdateStatus(true);
}

void App::SortResults() {
    auto cmp = [this](const std::pair<int, int>& a, const std::pair<int, int>& b) {
        const Record& ra = store.records[a.first];
        const Record& rb = store.records[b.first];
        switch (sortMode) {
        case 1: if (ra.mtimeMs != rb.mtimeMs) return ra.mtimeMs > rb.mtimeMs; break;
        case 2: if (ra.ctimeMs != rb.ctimeMs) return ra.ctimeMs > rb.ctimeMs; break;
        case 3: if (ra.size != rb.size) return ra.size > rb.size; break;
        case 4: {
            int c = ra.nameLower.compare(rb.nameLower);
            if (c != 0) return c < 0;
            break;
        }
        default:
            if (a.second != b.second) return a.second > b.second;
            break;
        }
        if (ra.mtimeMs != rb.mtimeMs) return ra.mtimeMs > rb.mtimeMs;
        return ra.nameLower < rb.nameLower;
    };
    std::sort(results.begin(), results.end(), cmp);
}

void App::RefreshList() {
    if (list) {
        list->ItemCount = (int)results.size();
        list->Reset();
    }
    UpdateStatus(true);
}

void App::ApplyContentResults(std::vector<std::pair<std::wstring, textfile::Hit>>&& hits, int gen) {
    if (gen != searchGen) return;   // 期间用户又改了查询，这批结果已经过期
    contentSearching = false;
    std::unordered_map<std::wstring, int> byPath;
    byPath.reserve(store.records.size() * 2);
    for (size_t i = 0; i < store.records.size(); ++i) byPath[Lower(store.records[i].path)] = (int)i;

    std::vector<bool> present(store.records.size(), false);
    for (const auto& p : results) present[p.first] = true;

    int added = 0;
    for (auto& h : hits) {
        auto it = byPath.find(Lower(h.first));
        if (it == byPath.end()) continue;
        int idx = it->second;
        if (!PassFilter(store.records[idx])) continue;
        contentHits[idx] = h.second;
        if (!present[idx]) {
            results.emplace_back(idx, 30);
            present[idx] = true;
            ++added;
        }
    }
    SortResults();
    RefreshList();
    wchar_t buf[128];
    swprintf_s(buf, L"内容命中 %zu 个文件（新增 %d 条）", hits.size(), added);
    Flash(buf);
}

// ---------------- 侧栏 ----------------

void App::AddSideHeader(const std::wstring& text) {
    auto l = std::make_shared<vcui::Label>(text, 12.f, 600);
    l->MT = 12.f;
    l->MB = 2.f;
    l->PL = 10.f;
    l->Color = surface ? surface->Th().t.text3 : D2D1_COLOR_F{0, 0, 0, 0};
    sideBox->Add(l);
}

void App::AddSideItem(const std::wstring& title, const std::wstring& count, Facet f, int val,
                      const std::wstring& tag) {
    auto row = std::make_shared<vcui::ListRow>(title, L"", count);
    row->H = 34.f;
    row->Selected = (facet == f && facetVal == val && IEquals(facetTag, tag));
    row->Clicked = [this, f, val, tag] {
        facet = f;
        facetVal = val;
        facetTag = tag;
        Touch();
        RebuildSidebar();
        RunSearch();
    };
    sideBox->Add(row);
}

void App::AddSideRootItem(const std::wstring& title, const std::wstring& count, int rootIndex) {
    auto box = std::make_shared<vcui::Stack>(vcui::Stack::Row, 2.f);
    box->H = 34.f;
    auto row = std::make_shared<vcui::ListRow>(title, L"", count);
    row->Grow = 1.f;
    row->H = 34.f;
    row->Selected = (facet == Facet::Root && facetVal == rootIndex);
    row->Tooltip = L"左键只看这个目录，右键可移除";
    row->Clicked = [this, rootIndex] {
        facet = Facet::Root;
        facetVal = rootIndex;
        facetTag.clear();
        Touch();
        RebuildSidebar();
        RunSearch();
    };
    row->RightClicked = [this, rootIndex](float x, float y) { ShowRootMenu(rootIndex, x, y); };
    box->Add(std::shared_ptr<vcui::Widget>(row));

    auto del = std::make_shared<vcui::IconButton>(L"\uE74D");
    del->W = 26.f;
    del->H = 26.f;
    del->Tooltip = L"从收录中移除";
    vcui::IconButton* rawDel = del.get();
    (void)rawDel;
    del->Clicked = [this, rootIndex] { RemoveRoot(rootIndex); };
    box->Add(std::shared_ptr<vcui::Widget>(del));

    sideBox->Add(std::shared_ptr<vcui::Widget>(box));
}

void App::RebuildSidebar() {
    if (!sideBox) return;
    sideBox->Clear();

    size_t total = store.records.size();
    size_t catN[7] = {};
    size_t timeN[5] = {};
    size_t bigN = 0, smallN = 0;
    std::vector<size_t> rootN(store.roots.size(), 0);
    std::vector<std::pair<std::wstring, size_t>> extN;
    std::vector<std::pair<std::wstring, size_t>> tags;
    uint64_t totalBytes = 0;

    for (const auto& r : store.records) {
        catN[(int)r.cat]++;
        timeN[TimeBucket(r.mtimeMs)]++;
        if (r.size >= 100ull * 1024 * 1024) ++bigN;
        if (r.size < 10ull * 1024) ++smallN;
        if (r.root >= 0 && r.root < (int)rootN.size()) rootN[r.root]++;
        totalBytes += r.size;
        {
            bool found = false;
            for (auto& kv : extN) {
                if (kv.first == r.ext) { kv.second++; found = true; break; }
            }
            if (!found) extN.emplace_back(r.ext, 1);
        }
        for (const auto& t : r.tags) {
            bool found = false;
            for (auto& kv : tags) {
                if (IEquals(kv.first, t)) { kv.second++; found = true; break; }
            }
            if (!found) tags.emplace_back(t, 1);
        }
    }

    std::sort(extN.begin(), extN.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });

    AddSideHeader(L"全部");
    AddSideItem(L"所有文件", Thousands(total), Facet::All, 0, L"");

    if (!extN.empty()) {
        AddSideHeader(L"后缀");
        size_t shown = 0;
        for (const auto& e : extN) {
            if (shown >= 14) break;
            std::wstring label = e.first.empty() ? L"无后缀" : (L"." + e.first);
            AddSideItem(label, Thousands(e.second), Facet::Ext, 0, e.first);
            ++shown;
        }
        if (extN.size() > shown) {
            auto more = std::make_shared<vcui::Label>(
                L"其余 " + Thousands(extN.size() - shown) + L" 种后缀未列出", 11.f, 400);
            more->PL = 10.f;
            more->MT = 2.f;
            more->Color = surface ? surface->Th().t.text3 : D2D1_COLOR_F{0, 0, 0, 0};
            sideBox->Add(more);
        }
    }

    AddSideHeader(L"类别");
    for (int c = 1; c <= 6; ++c) {
        std::wstring name = CatName((Cat)c);
        AddSideItem(name, Thousands(catN[c]), Facet::Cat, c, L"");
    }

    AddSideHeader(L"时间（修改）");
    const wchar_t* tn[5] = {L"", L"今天", L"七天内", L"三十天内", L"更早"};
    for (int i = 1; i <= 4; ++i) {
        AddSideItem(tn[i], Thousands(timeN[i]), Facet::Time, i, L"");
    }

    AddSideHeader(L"大小");
    AddSideItem(L"超过 100 MB", Thousands(bigN), Facet::Size, 1, L"");
    AddSideItem(L"小于 10 KB", Thousands(smallN), Facet::Size, 2, L"");

    if (!store.roots.empty()) {
        AddSideHeader(L"收录目录");
        for (size_t i = 0; i < store.roots.size(); ++i) {
            std::wstring name = xgfs::FileName(store.roots[i]);
            if (name.empty()) name = store.roots[i];
            AddSideRootItem(name, Thousands(rootN[i]), (int)i);
        }
    }

    if (!tags.empty()) {
        AddSideHeader(L"标签");
        for (const auto& t : tags) AddSideItem(t.first, Thousands(t.second), Facet::Tag, 0, t.first);
    }

    wchar_t buf[256];
    swprintf_s(buf, L"合计 %s 个文件 · %s", Thousands(total).c_str(), FmtSize(totalBytes).c_str());
    auto sum = std::make_shared<vcui::Label>(buf, 12.f, 400);
    sum->MT = 14.f;
    sum->PL = 10.f;
    sum->Color = surface ? surface->Th().t.text3 : D2D1_COLOR_F{0, 0, 0, 0};
    sideBox->Add(sum);
}

// ---------------- 状态 ----------------

void App::UpdateStatus(bool force) {
    if (!status) return;
    int64_t now = NowMs();
    if (!force && now - lastStatus < 400) return;
    lastStatus = now;

    std::wstring s;
    if (scanning) {
        wchar_t buf[128];
        swprintf_s(buf, L"扫描中… 已读 %s 个文件", Thousands(scanFiles.load()).c_str());
        s = buf;
    } else if (contentSearching) {
        wchar_t buf[128];
        swprintf_s(buf, L"内容搜索中… 已查 %s 个文件，命中 %zu",
                   Thousands(searchFiles.load()).c_str(), contentHits.size());
        s = buf;
    } else {
        wchar_t buf[256];
        if (store.roots.empty()) {
            swprintf_s(buf, L"还没有收录目录：点右上角「添加目录」，或把文件夹拖进窗口");
        } else {
            std::wstring saved = store.lastSavedMs ? FmtDate(store.lastSavedMs) : L"尚未保存";
            swprintf_s(buf, L"收录 %s 个文件 · 当前 %s 条 · 缓存 %s%s",
                       Thousands(store.records.size()).c_str(), Thousands(results.size()).c_str(),
                       saved.c_str(), store.dirty ? L"（有未落盘改动）" : L"");
        }
        s = buf;
    }
    bool flashing = !flashMsg.empty() && now < flashUntil;
    if (!flashing && !flashMsg.empty()) flashMsg.clear();
    if (status) {
        D2D1_COLOR_F c = (surface && flashing) ? (flashErr ? D2D1::ColorF(0xC42B1C) : surface->Th().t.accent)
                                              : (surface ? surface->Th().t.text2 : D2D1::ColorF(0x000000));
        if (flashing) s = flashMsg + L"　·　" + s;
        bool changed = status->Text != s || status->Color.r != c.r || status->Color.g != c.g ||
                       status->Color.b != c.b;
        status->Text = s;
        status->Color = c;
        if (changed && surface) surface->Invalidate();
    }
}

void App::Flash(const std::wstring& text, bool err, float seconds) {
    flashMsg = text;
    flashErr = err;
    flashUntil = NowMs() + (int64_t)(seconds * 1000.f);
    Touch();
    UpdateStatus(true);
}

void App::OnTick() {
    uiQueue.RunPending(32);

    int64_t now = NowMs();
    if (searchDirty && now - searchAt >= 110) {
        RunSearch();
        searchDirty = false;
    }
    UpdateStatus(false);

    // 空闲落盘：超过设定分钟没有任何交互
    if (store.dirty && lastActivity && now - lastActivity >= (int64_t)store.settings.idleMinutes * 60000) {
        if (SaveCache()) {
            Flash(L"空闲满时，索引已写入 index.json");
        }
    }
}

// ---------------- 行操作 ----------------

void App::OpenRecord(int resultIndex) {
    if (resultIndex < 0 || resultIndex >= (int)results.size()) return;
    const Record& r = store.records[results[resultIndex].first];
    if (!xgfs::Exists(r.path)) {
        Flash(L"文件已不存在，可能已被移动或删除", true);
        return;
    }
    ShellExecuteW(surface->Hwnd(), L"open", r.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    Touch();
}

void App::RevealRecord(int resultIndex) {
    if (resultIndex < 0 || resultIndex >= (int)results.size()) return;
    const Record& r = store.records[results[resultIndex].first];
    std::wstring args = L"/select,\"" + r.path + L"\"";
    ShellExecuteW(surface->Hwnd(), L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    Touch();
}

void App::CopyPath(int resultIndex) {
    if (resultIndex < 0 || resultIndex >= (int)results.size()) return;
    const std::wstring& p = store.records[results[resultIndex].first].path;
    if (OpenClipboard(surface->Hwnd())) {
        EmptyClipboard();
        size_t bytes = (p.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void* dst = GlobalLock(mem);
            if (dst) {
                memcpy(dst, p.c_str(), bytes);
                GlobalUnlock(mem);
                SetClipboardData(CF_UNICODETEXT, mem);
            }
        }
        CloseClipboard();
        Flash(L"路径已复制");
    }
    Touch();
}

void App::BeginTag(int resultIndex) {
    if (resultIndex < 0 || resultIndex >= (int)results.size()) return;
    tagTarget = results[resultIndex].first;
    const Record& r = store.records[tagTarget];
    if (tagBar) {
        // 用覆盖层定位，位置完全由客户端尺寸算，避免被布局挤到看不见的地方
        D2D1_SIZE_F cs = surface->ClientSize();
        tagBar->W = 600.f;
        tagBar->H = 46.f;
        tagBar->X = cs.width - tagBar->W - 16.f;
        tagBar->Y = cs.height - tagBar->H - 54.f;
        tagBar->Visible = true;
        if (!tagOverlayOpen) {
            surface->AddOverlay(tagBarPtr);
            tagOverlayOpen = true;
        }
    }
    if (tagInput) {
        tagInput->Text.clear();
        if (!r.tags.empty()) {
            std::wstring join;
            for (size_t i = 0; i < r.tags.size(); ++i) {
                if (i) join += L", ";
                join += r.tags[i];
            }
            tagInput->Text = join;
        }
        surface->SetFocus(tagInput);
    }
    if (surface) surface->Invalidate();
    Touch();
}

void App::CloseTagPanel() {
    tagTarget = -1;
    if (tagBar) tagBar->Visible = false;
    if (tagOverlayOpen && surface) {
        surface->RemoveOverlay(tagBar);
        tagOverlayOpen = false;
    }
    if (surface) surface->Invalidate();
    Touch();
}

void App::ShowRootMenu(int rootIndex, float x, float y) {
    if (rootIndex < 0 || rootIndex >= (int)store.roots.size()) return;
    auto menu = std::make_shared<vcui::Menu>();
    menu->Items = {
        {L"只看这个目录", L"\uE8B7", L""},
        {L"从收录中移除", L"\uE74D", L"", false, false, true},
    };
    menu->Chosen = [this, rootIndex](int k) {
        if (k == 0) {
            facet = Facet::Root;
            facetVal = rootIndex;
            facetTag.clear();
            RebuildSidebar();
            RunSearch();
            Touch();
        } else if (k == 1) {
            RemoveRoot(rootIndex);
        }
    };
    vcui::Menu::Open(menu, sideScroll, x, y);
}

void App::RemoveRoot(int rootIndex) {
    if (rootIndex < 0 || rootIndex >= (int)store.roots.size()) return;
    std::wstring name = xgfs::FileName(store.roots[rootIndex]);
    if (name.empty()) name = store.roots[rootIndex];

    size_t dropped = 0;
    std::vector<Record> keep;
    keep.reserve(store.records.size());
    for (auto& r : store.records) {
        if (r.root == rootIndex) {
            ++dropped;
            continue;
        }
        if (r.root > rootIndex) --r.root;
        keep.push_back(std::move(r));
    }
    store.records.swap(keep);
    store.roots.erase(store.roots.begin() + rootIndex);

    if (facet == Facet::Root) {
        if (facetVal == rootIndex) {
            facet = Facet::All;
            facetVal = 0;
            facetTag.clear();
        } else if (facetVal > rootIndex) {
            --facetVal;
        }
    }

    MarkDirty();
    SaveCache();
    RebuildSidebar();
    RunSearch();
    Flash(L"已移除收录目录：" + name + L"（含 " + Thousands(dropped) + L" 个文件）");
    Touch();
}

// ---------------- 设置 ----------------

void App::OpenSettings() {
    if (!setPanelPtr) return;
    if (setExclusions) {
        std::wstring join;
        for (size_t i = 0; i < store.settings.exclusions.size(); ++i) {
            if (i) join += L", ";
            join += store.settings.exclusions[i];
        }
        setExclusions->Text = join;
    }
    if (setContentMb)
        setContentMb->Text = std::to_wstring(store.settings.contentMaxBytes / (1024ull * 1024ull));
    if (setSkipMb) setSkipMb->Text = std::to_wstring(store.settings.skipBytes / (1024ull * 1024ull));
    if (setIdleMin) setIdleMin->Text = std::to_wstring(store.settings.idleMinutes);

    D2D1_SIZE_F cs = surface->ClientSize();
    setPanelPtr->W = 600.f;
    setPanelPtr->H = 276.f;
    setPanelPtr->X = (cs.width - setPanelPtr->W) * .5f;
    setPanelPtr->Y = (cs.height - setPanelPtr->H) * .42f;
    setPanelPtr->Visible = true;
    if (!setOverlayOpen) {
        surface->AddOverlay(setPanelPtr);
        setOverlayOpen = true;
    }
    surface->Invalidate();
    Touch();
}

void App::CloseSettings() {
    if (setPanelPtr) setPanelPtr->Visible = false;
    if (setOverlayOpen && surface) {
        surface->RemoveOverlay(setPanelPtr.get());
        setOverlayOpen = false;
    }
    if (surface) surface->Invalidate();
    Touch();
}

void App::SaveSettings() {
    auto num = [](const std::wstring& s, int64_t defVal, int64_t lo, int64_t hi) -> int64_t {
        if (s.empty()) return defVal;
        wchar_t* end = nullptr;
        long long v = wcstoll(s.c_str(), &end, 10);
        if (end == s.c_str()) return defVal;
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        return v;
    };

    if (setExclusions) {
        std::vector<std::wstring> ex;
        std::wstring cur;
        auto flush = [&] {
            size_t b = cur.find_first_not_of(L" \t");
            size_t e = cur.find_last_not_of(L" \t");
            if (b != std::wstring::npos) {
                std::wstring item = Lower(cur.substr(b, e - b + 1));
                if (!item.empty()) ex.push_back(item);
            }
            cur.clear();
        };
        for (wchar_t c : setExclusions->Text) {
            // 空格不算分隔符：目录名本身可能带空格（System Volume Information）
            if (c == L',' || c == L'，' || c == L';' || c == L'；' || c == L'、') flush();
            else cur.push_back(c);
        }
        flush();
        store.settings.exclusions = ex;
    }
    if (setContentMb)
        store.settings.contentMaxBytes = (uint64_t)num(setContentMb->Text, 2, 1, 4096) * 1024ull * 1024ull;
    if (setSkipMb) store.settings.skipBytes = (uint64_t)num(setSkipMb->Text, 50, 0, 1024 * 1024) * 1024ull * 1024ull;
    if (setIdleMin) store.settings.idleMinutes = (int)num(setIdleMin->Text, 20, 1, 1440);

    MarkDirty();
    SaveCache();
    CloseSettings();
    Flash(L"设置已保存，下次扫描生效");
    Touch();
}

void App::CommitTag() {
    if (tagTarget < 0 || tagTarget >= (int)store.records.size()) return;
    if (!tagInput) return;
    std::wstring text = tagInput->Text;
    std::wstring cur;
    for (size_t i = 0; i <= text.size(); ++i) {
        wchar_t c = (i < text.size()) ? text[i] : L',';
        if (c == L',' || c == L'，' || c == L';' || c == L'；') {
            size_t b = cur.find_first_not_of(L" \t");
            size_t e = cur.find_last_not_of(L" \t");
            std::wstring tag = (b == std::wstring::npos) ? L"" : cur.substr(b, e - b + 1);
            if (!tag.empty()) {
                bool dup = false;
                for (const auto& t : store.records[tagTarget].tags)
                    if (IEquals(t, tag)) dup = true;
                if (!dup) store.records[tagTarget].tags.push_back(tag);
            }
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    MarkDirty();
    RebuildSidebar();
    RefreshList();
    Flash(L"标签已更新");
    CloseTagPanel();
    Touch();
}

void App::ClearTags() {
    if (tagTarget < 0 || tagTarget >= (int)store.records.size()) return;
    store.records[tagTarget].tags.clear();
    MarkDirty();
    RebuildSidebar();
    RefreshList();
    if (tagInput) tagInput->Text.clear();
    Touch();
}

void App::ShowMenu(int resultIndex, float x, float y) {
    auto menu = std::make_shared<vcui::Menu>();
    menu->Items = {
        {L"打开", L"\uE8E5", L"Enter"},
        {L"打开所在文件夹", L"\uE838", L""},
        {L"复制完整路径", L"\uE8C8", L""},
        {L"", L"", L"", true},
        {L"打标签…", L"\uE8EC", L""},
        {L"从索引移除", L"\uE74D", L"", false, true, true},
    };
    menu->Chosen = [this, resultIndex](int k) {
        switch (k) {
        case 0: OpenRecord(resultIndex); break;
        case 1: RevealRecord(resultIndex); break;
        case 2: CopyPath(resultIndex); break;
        case 4: BeginTag(resultIndex); break;
        case 5: {
            if (resultIndex < 0 || resultIndex >= (int)results.size()) break;
            int idx = results[resultIndex].first;
            std::wstring name = store.records[idx].name;
            store.RemoveAt((size_t)idx);
            MarkDirty();
            RebuildSidebar();
            RunSearch();
            Flash(L"已从索引移除：" + name);
            Touch();
            break;
        }
        default: break;
        }
    };
    vcui::Menu::Open(menu, list, x, y);
}

// ---------------- 入口 ----------------

int RunApp() {
    App app;
    g_app = &app;
    app.InitPaths();

    // 缓存存在就先读，界面秒开；随后后台重扫对账
    std::wstring err;
    if (!app.store.Load(app.cachePath)) {
        // 首次运行或缓存损坏，不影响启动
    }

    vcui::AppOptions opt;
    opt.Title = L"文件索引器";
    opt.Width = 1180;
    opt.Height = 740;
    opt.MinWidth = 820;
    opt.MinHeight = 520;
    opt.Build = [&app](vcui::Widget& body) { app.BuildUi(body); };

    auto surface = vcui::CreateAppSurface(opt);
    if (!surface) {
        MessageBoxW(nullptr, L"窗口创建失败", L"文件索引器", MB_ICONERROR);
        return 1;
    }
    app.surface = surface.get();
    app.AttachWindow();
    app.AfterCreate();

    int rc = vcui::RunAppLoop();

    app.scanTok.Cancel();
    app.searchTok.Cancel();
    app.pool.Shutdown(false);
    if (app.store.dirty) app.SaveCache();
    g_app = nullptr;
    return rc;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HANDLE single = CreateMutexW(nullptr, TRUE, L"XG.FileIndexer.SingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"索引器已经开着一个了。", L"文件索引器", MB_ICONINFORMATION);
        return 0;
    }

    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int rc = RunApp();
    if (SUCCEEDED(co)) CoUninitialize();
    if (single) CloseHandle(single);
    return rc;
}
