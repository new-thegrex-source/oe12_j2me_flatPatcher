#include "Core.h"
#include "resource.h"

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using oe::Bytes;
using oe::Game;
using oe::Inputs;

#if OE_PATCHER_EDITION == 1
constexpr Game Edition = Game::OE1;
constexpr wchar_t GameTitle[] = L"Orcs & Elves";
constexpr wchar_t WindowTitle[] = L"Orcs & Elves · Flat Texture Patcher";
#elif OE_PATCHER_EDITION == 2
constexpr Game Edition = Game::OE2;
constexpr wchar_t GameTitle[] = L"Orcs & Elves II";
constexpr wchar_t WindowTitle[] = L"Orcs & Elves II · Flat Texture Patcher";
#else
#error An Orcs and Elves edition must be selected for this executable.
#endif

constexpr wchar_t WindowClass[] = L"OEFlatTexturePatcher";
constexpr int ClientWidth = 660, ClientHeight = 432;
constexpr int EntryId = 200, BrowseId = 210, PatchId = 220;
enum Field { SourceJar, Ftexels, BrewBar, SourceJad, FieldCount };

struct FieldLabel {
    const wchar_t* description;
    const wchar_t* filterName;
    const wchar_t* pattern;
};

constexpr std::array<FieldLabel, FieldCount> FieldLabels = {{
    {L"Исходный JAR игры", L"Java ME JAR", L"*.jar"},
    {Edition == Game::OE1 ? L"Или ftexels.bin из BREW первой части" : L"ftexels.bin из BREW второй части", L"Текстуры BREW", L"*.bin"},
    {Edition == Game::OE1 ? L"Архив BREW orcsandelves.bar" : L"Архив BREW .bar для точных цветов и раскладки (необязательно)", L"BREW BAR", L"*.bar"},
    {L"Исходный JAD, если есть (необязательно)", L"Java ME JAD", L"*.jad"}
}};

constexpr std::array<Field, FieldCount> RowOrder = {{SourceJar,
    Edition == Game::OE1 ? BrewBar : Ftexels, Edition == Game::OE1 ? Ftexels : BrewBar, SourceJad}};

void CheckResult(HRESULT result, const char* message) {
    if (FAILED(result)) throw std::runtime_error(message);
}

std::wstring Wide(std::string_view text) {
    if (text.empty()) return {};
    UINT encoding = CP_UTF8;
    int size = MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!size) {
        encoding = CP_ACP;
        size = MultiByteToWideChar(encoding, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    }
    std::wstring result(size, L'\0');
    if (size) MultiByteToWideChar(encoding, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::wstring GetText(HWND control) {
    std::wstring value(static_cast<std::size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
    const auto first = std::find_if_not(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](wchar_t ch) { return std::iswspace(ch) != 0; }).base();
    return first < last ? std::wstring(first, last) : std::wstring();
}

Bytes LoadOverlay(HINSTANCE instance) {
    const HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(IDR_FLAT_RENDERER), RT_RCDATA);
    const HGLOBAL handle = resource ? LoadResource(instance, resource) : nullptr;
    const auto data = handle ? static_cast<const std::uint8_t*>(LockResource(handle)) : nullptr;
    const auto size = resource ? SizeofResource(instance, resource) : 0;
    if (!data || !size) throw std::runtime_error("Cannot load the embedded Java ME renderer.");
    return Bytes(data, data + size);
}

fs::path SelectFile(HWND owner, const FieldLabel& field, const fs::path& source = {}) {
    const bool save = !source.empty();
    ComPtr<IFileDialog> dialog;
    CheckResult(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())),
                "Cannot open the Windows file dialog.");
    FILEOPENDIALOGOPTIONS options{};
    CheckResult(dialog->GetOptions(&options), "Cannot read file dialog options.");
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
    if (save) options &= ~FOS_OVERWRITEPROMPT;
    else options |= FOS_FILEMUSTEXIST;
    CheckResult(dialog->SetOptions(options), "Cannot configure the file dialog.");
    const COMDLG_FILTERSPEC filters[] = {{field.filterName, field.pattern}, {L"Все файлы", L"*.*"}};
    dialog->SetFileTypes(save ? 1 : 2, filters);
    dialog->SetTitle(save ? L"Куда сохранить модифицированный JAR" : field.description);
    if (save) {
        dialog->SetDefaultExtension(L"jar");
        const auto name = source.stem().wstring() + L"-textured.jar";
        dialog->SetFileName(name.c_str());
        ComPtr<IShellItem> folder;
        const auto directory = fs::absolute(source).parent_path();
        if (SUCCEEDED(SHCreateItemFromParsingName(directory.c_str(), nullptr, IID_PPV_ARGS(folder.GetAddressOf()))))
            dialog->SetFolder(folder.Get());
    }
    const auto result = dialog->Show(owner);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    CheckResult(result, "The Windows file dialog could not complete.");
    ComPtr<IShellItem> item;
    CheckResult(dialog->GetResult(item.GetAddressOf()), "Cannot get the selected file.");
    PWSTR text = nullptr;
    CheckResult(item->GetDisplayName(SIGDN_FILESYSPATH, &text), "Cannot get the selected path.");
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(text, CoTaskMemFree);
    return fs::path(owned.get());
}

class Window {
public:
    explicit Window(HINSTANCE instance) : instance_(instance) {}
    ~Window() {
        if (bodyFont_) DeleteObject(bodyFont_);
        if (titleFont_) DeleteObject(titleFont_);
    }

    HWND Open() {
        WNDCLASSW cls{};
        cls.lpfnWndProc = Dispatch;
        cls.hInstance = instance_;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        cls.lpszClassName = WindowClass;
        if (!RegisterClassW(&cls)) throw std::runtime_error("Cannot register the application window.");
        dpi_ = GetDpiForSystem();
        RECT rect{0, 0, Scale(ClientWidth), Scale(ClientHeight)};
        AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
        HWND window = CreateWindowExW(0, WindowClass, WindowTitle, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
            rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance_, this);
        if (!window) throw std::runtime_error("Cannot create the application window.");
        return window;
    }

private:
    static LRESULT CALLBACK Dispatch(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
        auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            window = static_cast<Window*>(create->lpCreateParams);
            window->window_ = handle;
            SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
        }
        if (!window) return DefWindowProcW(handle, message, wParam, lParam);
        try { return window->Handle(message, wParam, lParam); }
        catch (const std::exception& error) {
            MessageBoxW(handle, Wide(error.what()).c_str(), WindowTitle, MB_OK | MB_ICONERROR);
            if (message == WM_CREATE) return -1;
            return 0;
        }
    }

    LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_CREATE:
            CreateControls();
            return 0;
        case WM_SIZE:
            if (create_) Layout();
            return 0;
        case WM_DPICHANGED: {
            dpi_ = LOWORD(wParam);
            SetFonts();
            const auto bounds = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window_, nullptr, bounds->left, bounds->top,
                bounds->right - bounds->left, bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto info = reinterpret_cast<MINMAXINFO*>(lParam);
            RECT bounds{0, 0, Scale(ClientWidth), Scale(ClientHeight)};
            AdjustWindowRectExForDpi(&bounds, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
            info->ptMinTrackSize = {bounds.right - bounds.left, bounds.bottom - bounds.top};
            return 0;
        }
        case WM_COMMAND: {
            const auto id = LOWORD(wParam);
            if (id >= EntryId && id < EntryId + FieldCount && HIWORD(wParam) == EN_CHANGE) UpdateButton();
            if (id >= BrowseId && id < BrowseId + FieldCount && HIWORD(wParam) == BN_CLICKED)
                Browse(static_cast<Field>(id - BrowseId));
            if (id == PatchId && HIWORD(wParam) == BN_CLICKED && IsWindowEnabled(create_)) RunPatch();
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wParam, lParam);
        }
    }

    int Scale(int value) const { return MulDiv(value, static_cast<int>(dpi_), 96); }

    HWND Control(const wchar_t* kind, const wchar_t* text, DWORD style, int id = 0, DWORD extended = 0) {
        HWND control = CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
            window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        if (!control) throw std::runtime_error("Cannot create application controls.");
        return control;
    }

    void CreateControls() {
        title_ = Control(L"STATIC", GameTitle, SS_LEFT | SS_NOPREFIX);
        subtitle_ = Control(L"STATIC", L"Текстуры пола и потолка для Java ME", SS_LEFT);
        for (const Field field : RowOrder) {
            labels_[field] = Control(L"STATIC", FieldLabels[field].description, SS_LEFT);
            entries_[field] = Control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, EntryId + field, WS_EX_CLIENTEDGE);
            SendMessageW(entries_[field], EM_SETLIMITTEXT, 32767, 0);
            browse_[field] = Control(L"BUTTON", L"Выбрать…", WS_TABSTOP | BS_PUSHBUTTON, BrowseId + field);
        }
        create_ = Control(L"BUTTON", L"Создать JAR и JAD…", WS_TABSTOP | BS_DEFPUSHBUTTON, PatchId);
        status_ = Control(L"STATIC", L"Патчер создаст отдельные файлы JAR и JAD.", SS_LEFT | SS_NOPREFIX);
        SetFonts();
        Layout();
        UpdateButton();
        SetFocus(entries_[SourceJar]);
    }

    void SetFonts() {
        const auto font = [this](int pt, int weight) {
            return CreateFontW(-MulDiv(pt, static_cast<int>(dpi_), 72), 0, 0, 0, weight,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        };
        const HFONT newBody = font(10, FW_NORMAL), newTitle = font(21, FW_SEMIBOLD);
        const auto apply = [](HWND ctrl, HFONT value) {
            SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(value ? value : GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        };
        apply(title_, newTitle);
        for (const HWND ctrl : {subtitle_, create_, status_}) apply(ctrl, newBody);
        for (const Field field : RowOrder) for (const HWND ctrl : {labels_[field], entries_[field], browse_[field]}) apply(ctrl, newBody);
        if (bodyFont_) DeleteObject(bodyFont_);
        if (titleFont_) DeleteObject(titleFont_);
        bodyFont_ = newBody;
        titleFont_ = newTitle;
    }

    void Layout() {
        RECT client{};
        GetClientRect(window_, &client);
        const int right = client.right - Scale(24);
        const auto place = [this](HWND control, int x, int y, int width, int height) {
            MoveWindow(control, Scale(x), Scale(y), width, Scale(height), TRUE);
        };
        place(title_, 24, 18, right - Scale(24), 42);
        place(subtitle_, 24, 61, right - Scale(24), 23);
        int y = 99;
        const int button = Scale(111);
        for (const Field field : RowOrder) {
            place(labels_[field], 24, y, right - Scale(24), 20);
            place(entries_[field], 24, y + 22, right - Scale(34) - button, 28);
            MoveWindow(browse_[field], right - button, Scale(y + 21), button, Scale(30), TRUE);
            y += 57;
        }
        place(create_, 24, y + 9, Scale(190), 34);
        place(status_, 24, y + 54, right - Scale(24), 39);
    }

    void UpdateButton() {
        if (!create_) return;
        const bool inputsReady = !GetText(entries_[SourceJar]).empty() &&
            (!GetText(entries_[Ftexels]).empty() || (Edition == Game::OE1 && !GetText(entries_[BrewBar]).empty()));
        EnableWindow(create_, inputsReady);
    }

    void Browse(Field field) {
        const auto selected = SelectFile(window_, FieldLabels[field]);
        if (selected.empty()) return;
        if (field == SourceJar) {
            const auto currentJad = GetText(entries_[SourceJad]);
            const auto existing = oe::SiblingJad(GetText(entries_[SourceJar]));
            if (currentJad.empty() || fs::path(currentJad) == existing)
                SetWindowTextW(entries_[SourceJad], oe::SiblingJad(selected).c_str());
        }
        SetWindowTextW(entries_[field], selected.c_str());
        UpdateButton();
    }

    void RunPatch() {
        Inputs input{GetText(entries_[SourceJar]), GetText(entries_[Ftexels]), GetText(entries_[BrewBar]),
                     GetText(entries_[SourceJad]), {}};
        input.output = SelectFile(window_, FieldLabels[SourceJar], input.game);
        if (input.output.empty()) return;
        EnableWindow(create_, FALSE);
        SetWindowTextW(status_, L"Создаю JAR и JAD…");
        UpdateWindow(window_);
        try {
            const auto jad = oe::PatchGame(Edition, input, LoadOverlay(instance_));
            const auto message = L"Готово: " + input.output.filename().wstring() + L" и " + jad.filename().wstring();
            SetWindowTextW(status_, message.c_str());
        } catch (const std::exception& error) {
            SetWindowTextW(status_, L"Не удалось применить патч.");
            MessageBoxW(window_, Wide(error.what()).c_str(), WindowTitle, MB_OK | MB_ICONERROR);
        }
        UpdateButton();
    }

    HINSTANCE instance_;
    HWND window_{}, title_{}, subtitle_{}, create_{}, status_{};
    std::array<HWND, FieldCount> labels_{}, entries_{}, browse_{};
    HFONT bodyFont_{}, titleFont_{};
    UINT dpi_ = 96;
};

void PrintLine(DWORD stream, std::wstring message) {
    message += L"\r\n";
    auto handle = GetStdHandle(stream);
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        handle = GetStdHandle(stream);
    }
    if (!handle || handle == INVALID_HANDLE_VALUE) return;
    DWORD mode, written;
    if (GetConsoleMode(handle, &mode)) {
        WriteConsoleW(handle, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
        return;
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(size, '\0');
    if (size) {
        WideCharToMultiByte(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), utf8.data(), size, nullptr, nullptr);
        WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
}

constexpr const wchar_t* Usage = Edition == Game::OE1
    ? L"OE1FlatsPatcher.exe game.jar output.jar [--bar orcsandelves.bar] [--ftexels ftexels.bin] [--jad original.jad]"
    : L"OE2FlatsPatcher.exe game.jar ftexels.bin output.jar [--bar orcsandelves2.bar] [--jad original.jad]";

int RunCommand(HINSTANCE instance, int argc, wchar_t** argv) {
    if (std::wstring_view(argv[1]) == L"--help" || std::wstring_view(argv[1]) == L"-h") {
        PrintLine(STD_OUTPUT_HANDLE, Usage);
        return 0;
    }
    const auto firstOption = Edition == Game::OE1 ? 3 : 4;
    if (argc < firstOption || (argc - firstOption) % 2) throw std::runtime_error("Invalid arguments. Run with --help for usage.");
    Inputs input;
    input.game = argv[1];
    input.output = argv[firstOption - 1];
    if constexpr (Edition == Game::OE2) input.ftexels = argv[2];
    for (int i = firstOption; i < argc; i += 2) {
        const std::wstring_view option(argv[i]);
        auto* path = option == L"--bar" ? &input.bar : option == L"--jad" ? &input.jad :
            option == L"--ftexels" && Edition == Game::OE1 ? &input.ftexels : nullptr;
        if (!path || !path->empty() || !argv[i + 1][0]) throw std::runtime_error("Invalid or repeated command option.");
        *path = argv[i + 1];
    }
    const auto jad = oe::PatchGame(Edition, input, LoadOverlay(instance));
    PrintLine(STD_OUTPUT_HANDLE, fs::absolute(input.output).wstring());
    PrintLine(STD_OUTPUT_HANDLE, jad.wstring());
    return 0;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
    if (!argv) return 1;

    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int result = 1;
    try {
        if (argc > 1) result = RunCommand(instance, argc, argv.get());
        else {
            CheckResult(com, "Cannot initialize Windows file dialogs.");
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            Window app(instance);
            const HWND handle = app.Open();
            ShowWindow(handle, show);
            UpdateWindow(handle);
            MSG msg{};
            BOOL read;
            while ((read = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
                if (!IsDialogMessageW(handle, &msg)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            result = read == 0 ? static_cast<int>(msg.wParam) : 1;
        }
    } catch (const std::exception& error) {
        const auto message = Wide(error.what());
        if (argc > 1) PrintLine(STD_ERROR_HANDLE, message);
        else MessageBoxW(nullptr, message.c_str(), WindowTitle, MB_OK | MB_ICONERROR);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
