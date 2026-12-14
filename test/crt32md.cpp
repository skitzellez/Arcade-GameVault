// Copyright (c) 2026 Skitzelles - part of Game Vault's arcade loader, GPL-3.0.
// 32-bit test built with /MD: needs vcruntime140.dll, msvcp140.dll and the UCRT (ucrtbase via api-ms-win-crt-*).
#include <windows.h>
#include <cstdio>
#include <sstream>
#include <string>
#include <thread>
#include <mutex>
#include <vector>
#include <stdexcept>
int main(int argc, char** argv) {
    std::ostringstream os;
    os << "crt32md: argc " << argc;
    std::vector<std::string> v;
    for (int i = 0; i < 1000; i++) v.push_back("item " + std::to_string(i));
    std::mutex m;
    int sum = 0;
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; t++) ts.emplace_back([&, t] { for (int i = 0; i < 1000; i++) { std::lock_guard<std::mutex> g(m); sum += t; } });
    for (auto& t : ts) t.join();
    int caught = 0;
    try { throw std::runtime_error("boom"); } catch (const std::exception& e) { caught = std::string(e.what()) == "boom"; }
    char buf[64];
    snprintf(buf, sizeof buf, " %.2f", 3.14159);
    os << ", last '" << v.back() << "', sum " << sum << ", caught " << caught << buf;
    OutputDebugStringA(os.str().c_str());
    printf("%s\n", os.str().c_str());
    return (sum == 6000 && caught) ? 78 : 1;
}
