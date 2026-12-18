// A Windows-only, statically linked entry point for the portable distribution.
// The release builder supplies the file list and each compressed resource.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "../../src/ui/platform/windows_startup_splash.hpp"
#include <compressapi.h>
#include <objbase.h>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <optional>
#include <shlobj.h>
#include <string_view>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
struct Item { const wchar_t* path; int resource; DWORD size; };
#include "portable_files.inc"


struct Splash {
    std::optional<mb2::desktop::WindowsStartupSplash> visual;
    HANDLE ready = nullptr;
    bool checking;

    Splash(HINSTANCE image, bool check) : checking(check) {
        GUID guid{};
        wchar_t id[40]{};
        if (SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, id, 40)) {
            const auto name = std::wstring(L"Local\\MegaBasterd2-Ready-") + id;
            ready = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
            if (ready) SetEnvironmentVariableW(L"MB2_DESKTOP_READY", name.c_str());
        }
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        visual.emplace(image, !checking);
    }

    void pump() const {
        MSG msg{};
        while (visual->handle() && PeekMessageW(&msg, visual->handle(), 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    bool wait(HANDLE child) {
        SetEnvironmentVariableW(L"MB2_DESKTOP_READY", nullptr);
        bool signalled = false;
        if (ready) {
            const HANDLE events[]{ready, child};
            const auto until = GetTickCount64() + 15000;
            while (GetTickCount64() < until) {
                const auto result = MsgWaitForMultipleObjects(2, events, FALSE, 100, QS_ALLINPUT);
                if (result == WAIT_OBJECT_0) { signalled = true; break; }
                if (result == WAIT_OBJECT_0 + 1 || result == WAIT_FAILED) break;
                pump();
            }
        }
        visual->close();
        return !checking || (visual->drawn() && signalled);
    }

    ~Splash() {
        if (ready) CloseHandle(ready);
    }
};

// Qt and the Windows loader also open these paths after extraction. Merely
// using extended paths in the unpacker leaves the plugins unreachable.
fs::path extractionRoot(const wchar_t* id) {
    const auto leaf = std::wstring(L"MegaBasterd2-") + id;
    // Reserve the separator, the trailing NUL and CreateDirectoryW's
    // extra allowance for a potential 8.3 child.
    size_t reserve = 0;
    for (const auto& file : files)
        reserve = std::max(reserve, std::wstring_view(file.path).size() + 2);
    for (const auto* dir : directories)
        reserve = std::max(reserve, std::wstring_view(dir).size() + 14);

    const auto candidate = [&](const fs::path& base) -> fs::path {
        if (!base.is_absolute()) return {};
        // A short alias alone is insufficient. Qt expands it again when
        // locating QML modules. Check the actual path before writing files.
        wchar_t full[MAX_PATH]{};
        const auto n = GetLongPathNameW(base.c_str(), full, MAX_PATH);
        if (!n || n >= MAX_PATH || n + 1 + leaf.size() + reserve > MAX_PATH) return {};
        return fs::path(full) / leaf;
    };
    std::error_code error;
    if (auto root = candidate(fs::temp_directory_path(error)); !root.empty()) return root;
    // Use a unique user-local directory only for the bundled runtime.
    // Never redirect downloads, TEMP or profiles in the child process.
    PWSTR local = nullptr;
    const auto hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(local, CoTaskMemFree);
    if (SUCCEEDED(hr) && local) {
        const fs::path base(local);
        if (auto root = candidate(base / L"Temp"); !root.empty()) return root;
        if (auto root = candidate(base); !root.empty()) return root;
    }
    throw std::runtime_error("temporary path too long");
}

struct Unpacked {
    fs::path root;
    std::vector<fs::path> created;
    DECOMPRESSOR_HANDLE decoder = nullptr;

    ~Unpacked() {
        if (decoder) CloseDecompressor(decoder);
        // Only remove the files we created, never traverse a user directory.
        for (auto i = created.rbegin(); i != created.rend(); ++i) DeleteFileW(i->c_str());
        if (!root.empty()) {
            for (auto dir : directories) RemoveDirectoryW((root / dir).c_str());
            RemoveDirectoryW(root.c_str());
        }
    }

    void extract(HMODULE image, const Splash& splash) {
        GUID guid{};
        wchar_t id[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40))
            throw std::runtime_error("temp");
        const auto candidate = extractionRoot(id);
        if (!CreateDirectoryW(candidate.c_str(), nullptr)) throw std::runtime_error("mkdir");
        root = candidate;
        if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &decoder))
            throw std::runtime_error("codec");
        std::vector<unsigned char> bytes;
        created.reserve(std::size(files));
        for (const auto& file : files) {
            splash.pump();
            const auto path = root / file.path;
            fs::create_directories(path.parent_path());
            const auto resource = FindResourceW(image, MAKEINTRESOURCEW(file.resource), RT_RCDATA);
            if (!resource) throw std::runtime_error("resource");
            const auto data = LockResource(LoadResource(image, resource));
            const auto length = SizeofResource(image, resource);
            bytes.resize(file.size);
            SIZE_T actual = 0;
            if (!data || !length || (file.size && (!Decompress(decoder, data, length, bytes.data(), bytes.size(), &actual)
                || actual != file.size))) throw std::runtime_error("decode");
            const auto out = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (out == INVALID_HANDLE_VALUE) throw std::runtime_error("create");
            DWORD written = 0;
            const auto saved = !file.size || WriteFile(out, bytes.data(), file.size, &written, nullptr);
            const auto closed = CloseHandle(out);
            created.push_back(path);
            if (!saved || !closed || written != file.size) throw std::runtime_error("write");
        }
    }
};
}

int WINAPI wWinMain(HINSTANCE image, HINSTANCE, PWSTR arguments, int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    try {
        const bool check = wcsstr(arguments, L"--check-startup") != nullptr;
        if (!check && !*arguments) {
            const auto name = std::wstring(L"Local\\MegaBasterd2-Show-") + version;
            if (const auto signal = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
                const auto activated = SetEvent(signal);
                CloseHandle(signal);
                if (activated) return EXIT_SUCCESS;
            }
        }
        std::wstring launcher(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, launcher.data(), static_cast<DWORD>(launcher.size()));
        if (length && length < launcher.size()) SetEnvironmentVariableW(L"MB2_PORTABLE_PATH", launcher.c_str());
        Unpacked app;
        Splash splash(image, check);
        app.extract(image, splash);
        const auto bin = app.root / L"bin";
        const auto target = bin / L"megabasterd2.exe";
        auto command = std::wstring(L"\"") + target.native() + L"\" " + arguments;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(target.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, bin.c_str(), &startup, &process))
            throw std::runtime_error("launch");
        CloseHandle(process.hThread);
        const bool started = splash.wait(process.hProcess);
        DWORD code = 1;
        if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
            GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hProcess);
        if (check && (!started || code != EXIT_SUCCESS))
            std::fprintf(stderr, "Portable child returned %lu, ready=%d\n", code, int(started));
        return started ? static_cast<int>(code) : EXIT_FAILURE;
    } catch (const std::exception& error) {
        if (wcsstr(arguments, L"--check-startup"))
            std::fprintf(stderr, "Portable extraction or launch failed: %s\n", error.what());
        else
            MessageBoxW(nullptr, L"Could not start MegaBasterd2. Check free space and access to your temporary folder.",
                        L"MegaBasterd2", MB_OK | MB_ICONERROR);
        return 1;
    }
}
