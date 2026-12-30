set -e
cd "$(dirname "$0")"
mk(){ n=$1; shift; { echo "LIBRARY $n.dll"; echo EXPORTS; for f in "$@"; do echo "  $f"; done; } > $n.def; llvm-dlltool -m i386:x86-64 -d $n.def -l $n.lib; }
mk kernel32 GetModuleHandleW GetModuleFileNameW CreateFileW ReadFile WriteFile CloseHandle GetFileSizeEx GetFileAttributesExW ExitProcess GetProcessHeap HeapAlloc HeapFree CreateProcessW CreateDirectoryW MoveFileExW GetACP MultiByteToWideChar WideCharToMultiByte
mk user32 RegisterClassExW CreateWindowExW ShowWindow UpdateWindow GetMessageW TranslateMessage DispatchMessageW DefWindowProcW PostQuitMessage LoadCursorW SetCursor GetClientRect InvalidateRect BeginPaint EndPaint GetDpiForWindow SetProcessDpiAwarenessContext AdjustWindowRectExForDpi SetWindowPos TrackMouseEvent GetDpiForSystem SystemParametersInfoW MessageBoxW
mk gdi32 CreateCompatibleDC
mk d2d1 D2D1CreateFactory
mk dwrite DWriteCreateFactory
mk version GetFileVersionInfoSizeW GetFileVersionInfoW VerQueryValueW 
mk ole32 CoInitializeEx CoCreateInstance CoTaskMemFree
clang --target=x86_64-pc-windows-msvc -O2 -ffreestanding -fno-stack-protector -mno-stack-arg-probe -fms-extensions -fno-builtin-sqrtf -Wall -Wno-unused-function -c ud_launcher.c -o ud_launcher.obj
llvm-rc /fo ud_launcher.res ud_launcher.rc
lld-link /subsystem:windows /entry:Start /nodefaultlib /Brepro /stack:0x100000,0x100000 /out:UntilDawnLauncher.exe ud_launcher.obj ud_launcher.res kernel32.lib user32.lib gdi32.lib d2d1.lib dwrite.lib version.lib ole32.lib
