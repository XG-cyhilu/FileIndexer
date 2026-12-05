#include "Pinyin.h"
#include <cstdio>
int main(){
    const wchar_t* names[] = {L"年度报告 2026.md", L"项目计划书.txt", L"猫咪照片.jpg", L"notes.md"};
    for (auto n : names) {
        auto f = py::Full(n); auto i = py::Initials(n);
        wprintf(L"%ls -> full=[%ls] init=[%ls]\n", n, f.c_str(), i.c_str());
    }
    wprintf(L"score(baogao)=%d\n", py::Score(L"年度报告 2026.md", py::Full(L"年度报告 2026.md"), py::Initials(L"年度报告 2026.md"), L"baogao", py::Full(L"baogao"), py::Initials(L"baogao")));
    return 0;
}