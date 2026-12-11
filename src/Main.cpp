#include "Core.h"
#include "resource.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs=std::filesystem;
using Microsoft::WRL::ComPtr;
using oe::Game;
using oe::Inputs;

constexpr wchar_t Title[]=L"Orcs & Elves · Flat Patcher";
constexpr wchar_t Usage[]=L"FlatsPatcher.exe game.jar output.jar [--bar game.bar] [--ftexels ftexels.bin] [--jad original.jad]";

void Check(HRESULT result,const char* error) {
    if (FAILED(result)) throw std::runtime_error(error);
}

std::wstring Wide(std::string_view text) {
    if (text.empty()) return {};
    UINT encoding=CP_UTF8;
    int size=MultiByteToWideChar(encoding,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0);
    if (!size) {
        encoding=CP_ACP;
        size=MultiByteToWideChar(encoding,0,text.data(),static_cast<int>(text.size()),nullptr,0);
    }
    std::wstring result(size,L'\0');
    if (size) MultiByteToWideChar(encoding,0,text.data(),static_cast<int>(text.size()),result.data(),size);
    return result;
}

bool HasExtension(const fs::path& path,const wchar_t* extension) {
    return _wcsicmp(path.extension().c_str(),extension)==0;
}

fs::path AppFolder() {
    std::wstring path(32768,L'\0');
    const auto length=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if (!length || length>=path.size()) throw std::runtime_error("Cannot locate the patcher folder.");
    path.resize(length);
    return fs::path(path).parent_path();
}

oe::Bytes Overlay(HINSTANCE instance,Game game) {
    const auto id=game==Game::OE1 ? IDR_FLAT_RENDERER_OE1 : IDR_FLAT_RENDERER_OE2;
    const auto resource=FindResourceW(instance,MAKEINTRESOURCEW(id),RT_RCDATA);
    const auto handle=resource ? LoadResource(instance,resource) : nullptr;
    const auto data=handle ? static_cast<const std::uint8_t*>(LockResource(handle)) : nullptr;
    const auto size=resource ? SizeofResource(instance,resource) : 0;
    if (!data || !size) throw std::runtime_error("Cannot load the embedded Java ME renderer.");
    return {data,data+size};
}

fs::path SelectFile(const wchar_t* title,const COMDLG_FILTERSPEC& filter,const fs::path& output={}) {
    const bool save=!output.empty();
    ComPtr<IFileDialog> dialog;
    Check(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog,nullptr,
        CLSCTX_INPROC_SERVER,IID_PPV_ARGS(dialog.GetAddressOf())),"Cannot open the Windows file dialog.");
    FILEOPENDIALOGOPTIONS options{};
    Check(dialog->GetOptions(&options),"Cannot read file dialog options.");
    options|=FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_NOCHANGEDIR;
    if (save) options&=~FOS_OVERWRITEPROMPT;
    else options|=FOS_FILEMUSTEXIST;
    Check(dialog->SetOptions(options),"Cannot configure the Windows file dialog.");
    const COMDLG_FILTERSPEC filters[]={filter,{L"Все файлы",L"*.*"}};
    dialog->SetFileTypes(save ? 1 : 2,filters);
    dialog->SetTitle(title);
    if (save) {
        dialog->SetDefaultExtension(L"jar");
        dialog->SetFileName(output.filename().c_str());
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(output.parent_path().c_str(),nullptr,
            IID_PPV_ARGS(folder.GetAddressOf())))) dialog->SetFolder(folder.Get());
    }
    const auto result=dialog->Show(nullptr);
    if (result==HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    Check(result,"The Windows file dialog could not complete.");
    ComPtr<IShellItem> item;
    Check(dialog->GetResult(item.GetAddressOf()),"Cannot get the selected file.");
    PWSTR text=nullptr;
    Check(item->GetDisplayName(SIGDN_FILESYSPATH,&text),"Cannot get the selected file path.");
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> owned(text,CoTaskMemFree);
    return fs::path(owned.get());
}

fs::path FindLocalBar(Game game,const fs::path& folder) {
    const auto preferred=folder/(game==Game::OE1 ? L"orcsandelves.bar" : L"orcsandelves2.bar");
    if (oe::IsMatchingBar(game,preferred)) return preferred;
    std::vector<fs::path> paths;
    std::error_code error;
    for (fs::directory_iterator it(folder,fs::directory_options::skip_permission_denied,error),end;
        !error && it!=end;it.increment(error)) {
        std::error_code status;
        if (it->is_regular_file(status) && HasExtension(it->path(),L".bar") && it->path()!=preferred)
            paths.push_back(it->path());
    }
    std::sort(paths.begin(),paths.end());
    for (const auto& path:paths) if (oe::IsMatchingBar(game,path)) return path;
    return {};
}

fs::path FindOrSelectBar(Game game,const fs::path& folder) {
    if (auto detected=FindLocalBar(game,folder);!detected.empty()) return detected;
    const auto title=game==Game::OE1 ? L"Выберите BREW BAR для Orcs & Elves" :
        L"Выберите BREW BAR для Orcs & Elves II";
    for (;;) {
        const auto selected=SelectFile(title,{L"Архив BREW BAR",L"*.bar"});
        if (selected.empty() || oe::IsMatchingBar(game,selected)) return selected;
        MessageBoxW(nullptr,L"В этом BAR нет нужных ресурсов для выбранной игры. Выберите другой файл.",
            Title,MB_OK|MB_ICONERROR);
    }
}

fs::path TexturedName(const fs::path& game) {
    return game.stem().wstring()+L"_textured.jar";
}

fs::path ChooseOutput(const fs::path& game,const fs::path& folder) {
    constexpr int nextToJar=100,nextToPatcher=101,custom=102;
    const auto filename=TexturedName(game);
    const auto gameFolder=fs::absolute(game).parent_path();
    const auto sourceLabel=L"Рядом с исходным JAR\n"+gameFolder.wstring();
    const auto patcherLabel=L"В папку патчера\n"+folder.wstring();
    const TASKDIALOG_BUTTON buttons[]={
        {nextToJar,sourceLabel.c_str()},
        {nextToPatcher,patcherLabel.c_str()},
        {custom,L"Выбрать другое место"}
    };
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize=sizeof(dialog);
    dialog.dwFlags=TDF_USE_COMMAND_LINKS|TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons=TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle=Title;
    dialog.pszMainInstruction=L"Куда сохранить текстурированный JAR?";
    dialog.pszContent=filename.c_str();
    dialog.cButtons=ARRAYSIZE(buttons);
    dialog.pButtons=buttons;
    dialog.nDefaultButton=nextToJar;
    int choice=0;
    Check(TaskDialogIndirect(&dialog,&choice,nullptr,nullptr),"Cannot open the destination dialog.");
    if (choice==nextToJar) return gameFolder/filename;
    if (choice==nextToPatcher) return folder/filename;
    if (choice==custom) return SelectFile(L"Сохранить текстурированный JAR",{L"Java ME JAR",L"*.jar"},gameFolder/filename);
    return {};
}

int RunDialogs(HINSTANCE instance,const fs::path& dropped={}) {
    Inputs input;
    input.game=dropped.empty() ? SelectFile(L"Выберите исходный JAR игры",{L"Java ME JAR",L"*.jar"}) : dropped;
    if (input.game.empty()) return 0;
    const auto game=oe::DetectGame(input.game);
    const auto folder=AppFolder();
    input.output=dropped.empty() ? ChooseOutput(input.game,folder) : folder/TexturedName(input.game);
    if (input.output.empty()) return 0;
    input.bar=FindOrSelectBar(game,folder);
    if (input.bar.empty()) return 0;
    const auto jad=oe::PatchGame(game,input,Overlay(instance,game));
    const auto message=L"Сохранены файлы\n"+fs::absolute(input.output).wstring()+L"\n"+jad.wstring();
    MessageBoxW(nullptr,message.c_str(),Title,MB_OK|MB_ICONINFORMATION);
    return 0;
}

void PrintLine(DWORD stream,std::wstring line) {
    line+=L"\r\n";
    auto handle=GetStdHandle(stream);
    if (!handle || handle==INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        handle=GetStdHandle(stream);
    }
    if (!handle || handle==INVALID_HANDLE_VALUE) return;
    DWORD mode=0,written=0;
    if (GetConsoleMode(handle,&mode)) {
        WriteConsoleW(handle,line.data(),static_cast<DWORD>(line.size()),&written,nullptr);
        return;
    }
    const auto length=WideCharToMultiByte(CP_UTF8,0,line.data(),static_cast<int>(line.size()),nullptr,0,nullptr,nullptr);
    std::string bytes(length,'\0');
    if (length) {
        WideCharToMultiByte(CP_UTF8,0,line.data(),static_cast<int>(line.size()),bytes.data(),length,nullptr,nullptr);
        WriteFile(handle,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr);
    }
}

int RunCommand(HINSTANCE instance,int argc,wchar_t** argv) {
    const std::wstring_view first=argv[1];
    if (first==L"--help" || first==L"-h") {
        PrintLine(STD_OUTPUT_HANDLE,Usage);
        return 0;
    }
    Inputs input;
    input.game=argv[1];
    int out=2;
    // Keep the old OE2 positional ftexels.bin invocation working.
    if (argc>=4 && HasExtension(argv[2],L".bin")) input.ftexels=argv[out++];
    if (argc<=out || (argc-out-1)%2) throw std::runtime_error("Invalid arguments. Run with --help for usage.");
    input.output=argv[out];
    for (int i=out+1;i<argc;i+=2) {
        const std::wstring_view option=argv[i];
        auto* path=option==L"--bar" ? &input.bar : option==L"--jad" ? &input.jad :
            option==L"--ftexels" ? &input.ftexels : nullptr;
        if (!path || !path->empty() || !argv[i+1][0]) throw std::runtime_error("Invalid or repeated command option.");
        *path=argv[i+1];
    }
    const auto game=oe::DetectGame(input.game);
    if (input.bar.empty() && input.ftexels.empty()) input.bar=FindLocalBar(game,AppFolder());
    if (input.bar.empty() && input.ftexels.empty())
        throw std::runtime_error("No matching BREW BAR in the patcher folder. Supply --bar game.bar.");
    const auto jad=oe::PatchGame(game,input,Overlay(instance,game));
    PrintLine(STD_OUTPUT_HANDLE,fs::absolute(input.output).wstring());
    PrintLine(STD_OUTPUT_HANDLE,jad.wstring());
    return 0;
}
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    int argc=0;
    std::unique_ptr<wchar_t*,decltype(&LocalFree)> argv(CommandLineToArgvW(GetCommandLineW(),&argc),LocalFree);
    if (!argv) return 1;
    const bool dropped=argc==2 && HasExtension(argv.get()[1],L".jar");
    const bool interactive=argc==1 || dropped;
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    int result=1;
    try {
        if (interactive) {
            Check(com,"Cannot initialize Windows file dialogs.");
            result=RunDialogs(instance,dropped ? fs::path(argv.get()[1]) : fs::path{});
        } else result=RunCommand(instance,argc,argv.get());
    } catch (const std::exception& error) {
        const auto message=Wide(error.what());
        if (interactive) MessageBoxW(nullptr,message.c_str(),Title,MB_OK|MB_ICONERROR);
        else PrintLine(STD_ERROR_HANDLE,message);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
