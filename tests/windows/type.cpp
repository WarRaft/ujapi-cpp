// type.exe <delay ms> <file>: the game's window brought to the front, then
// Enter, the file's text (UTF-8) typed as a keyboard in any layout types it
// (SendInput, KEYEVENTF_UNICODE: Windows makes a WM_CHAR of each
// character), Enter: a chat message sent. Run in the user's desktop session.
#include <windows.h>

#include <fstream>
#include <sstream>
#include <string>

namespace {

void key(WORD vk) {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

void unit(wchar_t c) {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wScan = in[1].ki.wScan = c;
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) {
        return 2;
    }
    int delay = _wtoi(argv[1]);
    std::ifstream f(argv[2], std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string text = ss.str();
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &w[0], n);

    HWND game = nullptr;
    for (int i = 0; i < 600 && !game; i++) {
        game = FindWindowW(L"Warcraft III", nullptr);
        if (!game) {
            Sleep(100);
        }
    }
    if (!game) {
        return 1;
    }
    Sleep(delay);
    SetForegroundWindow(game);
    Sleep(300);
    key(VK_RETURN);
    Sleep(300);
    for (wchar_t c : w) {
        unit(c);
        Sleep(60);
    }
    Sleep(300);
    key(VK_RETURN);
    return 0;
}
